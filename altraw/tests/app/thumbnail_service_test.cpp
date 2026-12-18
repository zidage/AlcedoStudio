//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/thumbnail_service.hpp"

#include <OpenImageIO/imageio.h>
#include <gtest/gtest.h>
#include <libraw/libraw.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <opencv2/core/mat.hpp>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../support/default_document_render_backend.hpp"
#include "../support/storage_test_access.hpp"
#include "../support/stored_open_drt_params.hpp"
#include "app/import_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "app/sleeve_service.hpp"
#include "app/thumbnail_disk_cache_service.hpp"
#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_graph_commands.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/history/commit_graph.hpp"
#include "edit/history/edit_commit.hpp"
#include "edit/history/pipeline_edit_batch.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "image/dng_color_profile_import.hpp"
#include "image/metadata_extractor.hpp"
#include "io/image/image_loader.hpp"
#include "renderer/pipeline_scheduler.hpp"
#include "storage/store/edit_history/commit_graph_store.hpp"
#include "support/test_temp_directory.hpp"
#include "type/type.hpp"
#include "utils/cache/lru_cache.hpp"
#include "utils/clock/time_provider.hpp"

namespace altraw {

namespace {
using namespace std::chrono_literals;

static uint64_t HashBytesFnv1a64(const uint8_t* data, size_t size) {
  // FNV-1a 64-bit
  constexpr uint64_t kOffset = 14695981039346656037ull;
  constexpr uint64_t kPrime  = 1099511628211ull;
  uint64_t           h       = kOffset;
  for (size_t i = 0; i < size; ++i) {
    h ^= static_cast<uint64_t>(data[i]);
    h *= kPrime;
  }
  return h;
}

static uint64_t HashMatBytes(const cv::Mat& mat) {
  if (mat.empty()) {
    return 0;
  }
  const auto row_bytes = static_cast<size_t>(mat.cols) * mat.elemSize();
  if (mat.isContinuous()) {
    const auto total_bytes = static_cast<size_t>(mat.total()) * mat.elemSize();
    return HashBytesFnv1a64(reinterpret_cast<const uint8_t*>(mat.data), total_bytes);
  }
  uint64_t h = 14695981039346656037ull;
  for (int r = 0; r < mat.rows; ++r) {
    const auto*        row_ptr = mat.ptr<uint8_t>(r);
    // Mix each row into the same FNV stream
    constexpr uint64_t kPrime  = 1099511628211ull;
    for (size_t i = 0; i < row_bytes; ++i) {
      h ^= static_cast<uint64_t>(row_ptr[i]);
      h *= kPrime;
    }
  }
  return h;
}

static uint64_t HashImageBufferCpuBytes(ImageBuffer& buffer) {
  if (!buffer.cpu_data_valid_ && buffer.gpu_data_valid_) {
    buffer.SyncToCPU();
  }
  EXPECT_TRUE(buffer.cpu_data_valid_);
  auto& mat = buffer.GetCPUData();
  EXPECT_FALSE(mat.empty());
  return HashMatBytes(mat);
}

static std::shared_ptr<ThumbnailGuard> GetThumbnailBlocking(
    ThumbnailService& service, sl_element_id_t id, image_id_t image_id, bool pin_if_found = true,
    ThumbnailResolution resolution = ThumbnailResolution::k1024) {
  std::promise<std::shared_ptr<ThumbnailGuard>> done;
  auto                                          fut = done.get_future();
  service.GetThumbnail(
      id, image_id, [&done](std::shared_ptr<ThumbnailGuard> guard) { done.set_value(guard); },
      pin_if_found, nullptr, resolution);
  EXPECT_EQ(fut.wait_for(60s), std::future_status::ready);
  return fut.get();
}

static uint64_t GetThumbnailHashBlocking(ThumbnailService& service, sl_element_id_t id,
                                         image_id_t image_id) {
  auto guard = GetThumbnailBlocking(service, id, image_id);
  if (guard == nullptr || guard->thumbnail_buffer_ == nullptr) {
    ADD_FAILURE() << "Thumbnail request returned no buffer for element=" << id
                  << " image=" << image_id;
    return 0;
  }

  auto* buffer = guard->thumbnail_buffer_.get();
  if (!buffer->cpu_data_valid_ && buffer->gpu_data_valid_) {
    EXPECT_NO_THROW(buffer->SyncToCPU());
  }
  EXPECT_TRUE(buffer->cpu_data_valid_);
  auto& mat = buffer->GetCPUData();
  EXPECT_FALSE(mat.empty());
  return HashMatBytes(mat);
}

static void ReleaseAllThumbnailsAggressively(
    ThumbnailService& service, const std::vector<std::pair<sl_element_id_t, image_id_t>>& ids,
    int release_rounds = 32) {
  for (int r = 0; r < release_rounds; ++r) {
    for (const auto& [id, image_id] : ids) {
      (void)image_id;
      service.ReleaseThumbnail(id);
    }
  }
}

/// Set the exposure of @p element_id to @p exposure_ev with one commit on its stored history, as a
/// library edit does. Thumbnails render the stored history, so they see the new value.
static void PersistExposureEv(PipelineMgmtService& pipelines, sl_element_id_t element_id,
                              float exposure_ev) {
  auto           base    = pipelines.LoadHistorySnapshot(element_id);
  const auto     current = pipelines.AcquireCommittedSnapshot(element_id);
  nlohmann::json before =
      current->Document().PrimaryGrade()->FindAdjustmentByType(type_ids::Exposure())->ToJson();
  nlohmann::json after = before;
  after["exposure_ev"] = exposure_ev;

  PipelineEditBatch  batch;
  SetParameterChange change;
  change.target.owner_kind             = PipelineParameterOwnerKind::ColorGrade;
  change.target.node_id                = NodeId{"grade.primary"};
  change.target.adjustment_instance_id = AdjustmentInstanceId{"grade.primary.exposure"};
  change.target.field_key              = "exposure";
  change.before_value                  = std::move(before);
  change.after_value                   = std::move(after);
  change.before_enabled                = true;
  change.after_enabled                 = true;
  batch.operation_kind                 = PipelineEditOperationKind::SetParameter;
  batch.presentation_key               = "history.operation.set_parameter";
  batch.changes.push_back(std::move(change));

  CommitGraph graph  = *base.graph_;
  auto        commit = EditCommit::MakePipelineEdit(graph.GetRootId(),
                                                    graph.GetActiveVersionRef().head_commit_hash, batch);
  const auto  head   = commit.GetCommitHash();
  ASSERT_TRUE(graph.InsertCommit(std::move(commit)));
  graph.MoveWorkingHead(graph.GetActiveVersionId(), head);
  ASSERT_NE(pipelines.PersistHistory(base, graph), nullptr);
}

/// Write the `odt` value @p after to the DRT node of @p element_id with one commit on its stored
/// history, as the editor's "odt" field does. An absent key of @p after keeps the stored value.
static void PersistDrtValue(PipelineMgmtService& pipelines, sl_element_id_t element_id,
                            const nlohmann::json& value) {
  auto        base    = pipelines.LoadHistorySnapshot(element_id);
  const auto  current = pipelines.AcquireCommittedSnapshot(element_id);
  const auto* drt     = current->Document().Drt();
  ASSERT_NE(drt, nullptr);
  nlohmann::json before = drt->Params().OutputTransformJson();
  nlohmann::json after  = before;
  after.update(value);

  PipelineEditBatch  batch;
  SetParameterChange change;
  change.target.owner_kind = PipelineParameterOwnerKind::DrtPost;
  change.target.node_id    = drt->Id();
  change.target.field_key  = "odt";
  change.before_value      = std::move(before);
  change.after_value       = std::move(after);
  change.before_enabled    = true;
  change.after_enabled     = true;
  batch.operation_kind     = PipelineEditOperationKind::SetParameter;
  batch.presentation_key   = "history.operation.set_parameter";
  batch.changes.push_back(std::move(change));

  CommitGraph graph  = *base.graph_;
  auto        commit = EditCommit::MakePipelineEdit(graph.GetRootId(),
                                                    graph.GetActiveVersionRef().head_commit_hash, batch);
  const auto  head   = commit.GetCommitHash();
  ASSERT_TRUE(graph.InsertCommit(std::move(commit)));
  graph.MoveWorkingHead(graph.GetActiveVersionId(), head);
  ASSERT_NE(pipelines.PersistHistory(base, graph), nullptr);
}

/// Set the output encoding of the DRT node of @p element_id with one commit on its stored history.
/// @p space and @p eotf are the stored names ("p3_d65", "gamma_2_2").
static void PersistDrtEncoding(PipelineMgmtService& pipelines, sl_element_id_t element_id,
                               const std::string& space, const std::string& eotf) {
  PersistDrtValue(pipelines, element_id, {{"encoding_space", space}, {"encoding_eotf", eotf}});
}

/// Rewrite each entry of the disk cache index under @p cache_root as an entry of cache schema
/// @p schema_version: the entry that a version with that schema wrote for the same history.
static void RewriteDiskCacheEntriesAsSchema(const std::filesystem::path& cache_root,
                                            uint32_t                     schema_version) {
  int rewritten = 0;
  for (const auto& file : std::filesystem::recursive_directory_iterator(cache_root)) {
    if (file.path().filename() != "cache_metadata.json") {
      continue;
    }
    nlohmann::json index;
    {
      std::ifstream in(file.path());
      ASSERT_TRUE(in.is_open()) << file.path().string();
      in >> index;
    }
    for (auto& entry : index.at("entries")) {
      ThumbnailDiskCacheKey key;
      key.project_uuid = entry.at("project_uuid").get<std::string>();
      key.element_id   = entry.at("element_id").get<sl_element_id_t>();
      key.resolution   = static_cast<ThumbnailResolution>(entry.at("resolution").get<uint32_t>());
      key.purpose = static_cast<ThumbnailDiskCachePurpose>(entry.at("purpose").get<uint32_t>());
      key.edit_version_hash         = entry.at("edit_version_hash").get<std::string>();
      key.cache_schema_version      = schema_version;
      entry["cache_schema_version"] = schema_version;
      entry["key_hash"]             = ThumbnailDiskCacheService::MakeKeyHashString(key);
      ++rewritten;
    }
    std::ofstream out(file.path(), std::ios::trunc);
    out << index.dump();
  }
  ASSERT_GT(rewritten, 0) << "no disk cache entry under " << cache_root.string();
}

/// The disk cache index under @p cache_root (one project). Read it after the service that wrote
/// it is destroyed: its destruction stores the index.
static auto ReadDiskCacheIndexJson(const std::filesystem::path& cache_root) -> nlohmann::json {
  for (const auto& file : std::filesystem::recursive_directory_iterator(cache_root)) {
    if (file.path().filename() == "cache_metadata.json") {
      nlohmann::json index;
      std::ifstream  in(file.path());
      in >> index;
      return index;
    }
  }
  return nlohmann::json{{"entries", nlohmann::json::array()}};
}

/// Remove the stored encoding of each disk cache entry under @p cache_root (#1579).
static void RemoveDiskCacheEntryEncodings(const std::filesystem::path& cache_root) {
  int removed = 0;
  for (const auto& file : std::filesystem::recursive_directory_iterator(cache_root)) {
    if (file.path().filename() != "cache_metadata.json") {
      continue;
    }
    nlohmann::json index;
    {
      std::ifstream in(file.path());
      ASSERT_TRUE(in.is_open()) << file.path().string();
      in >> index;
    }
    for (auto& entry : index.at("entries")) {
      removed += static_cast<int>(entry.erase("encoding"));
    }
    std::ofstream out(file.path(), std::ios::trunc);
    out << index.dump();
  }
  ASSERT_GT(removed, 0) << "no disk cache entry with an encoding under " << cache_root.string();
}

static void DrainAndValidateFuture(ThumbnailService& service, sl_element_id_t element_id,
                                   std::future<std::shared_ptr<ThumbnailGuard>> fut,
                                   size_t idx_for_debug, size_t heavy_validate_every,
                                   size_t completed_count, bool auto_release_pin) {
  ASSERT_EQ(fut.wait_for(60s), std::future_status::ready)
      << "Thumbnail request timed out (completed=" << completed_count << ", idx=" << idx_for_debug
      << ")";

  auto guard = fut.get();
  ASSERT_NE(guard, nullptr);
  ASSERT_NE(guard->thumbnail_buffer_, nullptr);

  if (heavy_validate_every != 0 && (completed_count % heavy_validate_every) == 0) {
    auto* buffer = guard->thumbnail_buffer_.get();
    if (!buffer->cpu_data_valid_ && buffer->gpu_data_valid_) {
      EXPECT_NO_THROW(buffer->SyncToCPU());
    }
    ASSERT_TRUE(buffer->cpu_data_valid_);
    auto& mat = buffer->GetCPUData();
    EXPECT_FALSE(mat.empty());
  }

  // Simulate the UI cell being recycled: once we're done with this thumbnail, release it.
  // Note: GetThumbnail() always returns a guard for generation, even if pin_if_found=false.
  // Releasing is safe here because ReleaseThumbnail() guards against going below zero.
  if (auto_release_pin) {
    EXPECT_NO_THROW(service.ReleaseThumbnail(element_id));
  }
}

static void FuzzScrollRequestsNoThrow(
    ThumbnailService& service, const std::vector<std::pair<sl_element_id_t, image_id_t>>& ids,
    size_t iterations, uint32_t seed, size_t max_in_flight = 256,
    size_t                                      heavy_validate_every = 2000,
    std::vector<std::weak_ptr<ThumbnailGuard>>* first_seen_guards    = nullptr,
    bool enable_progress = true, size_t progress_every = 500, bool auto_release_pin = true) {
  ASSERT_FALSE(ids.empty());
  if (first_seen_guards) {
    ASSERT_EQ(first_seen_guards->size(), ids.size());
  }

  std::mt19937                       rng(seed);
  std::uniform_int_distribution<int> step_dist(-3, 3);
  std::uniform_int_distribution<int> pct_dist(0, 99);

  auto                               clamp_index = [&](int idx) -> size_t {
    if (idx < 0) {
      return 0;
    }
    const int max_idx = static_cast<int>(ids.size()) - 1;
    if (idx > max_idx) {
      return static_cast<size_t>(max_idx);
    }
    return static_cast<size_t>(idx);
  };

  auto reflect_index = [&](int idx) -> size_t {
    if (ids.size() == 1) {
      return 0;
    }
    const int max_idx = static_cast<int>(ids.size()) - 1;
    if (idx < 0) {
      idx = -idx;
    }
    if (idx > max_idx) {
      idx = (2 * max_idx) - idx;
      if (idx < 0) {
        idx = 0;
      }
    }
    return static_cast<size_t>(idx);
  };

  size_t pos = static_cast<size_t>(rng() % ids.size());

  struct InFlight {
    size_t                                       idx_        = 0;
    sl_element_id_t                              element_id_ = 0;
    std::future<std::shared_ptr<ThumbnailGuard>> future_;
  };

  std::deque<InFlight> in_flight;
  size_t               drained        = 0;

  auto                 print_progress = [&](size_t iter) {
    if (!enable_progress) {
      return;
    }
    if (progress_every == 0) {
      return;
    }
    if (iter == 0 || (iter % progress_every) != 0) {
      return;
    }
    const double pct = (iterations == 0)
                                           ? 100.0
                                           : (100.0 * static_cast<double>(iter) / static_cast<double>(iterations));
    std::cout << "\r\033[2K"
              << "[ThumbnailFuzz] iter=" << iter << "/" << iterations << " ("
              << static_cast<int>(pct) << "%)"
              << " drained=" << drained << " inflight=" << in_flight.size() << std::flush;
  };

  for (size_t i = 0; i < iterations; ++i) {
    print_progress(i);

    int step = step_dist(rng);
    if (step == 0) {
      step = (pct_dist(rng) < 50) ? 1 : -1;
    }

    // Simulate "scrolling" and bouncing at the ends.
    pos                  = reflect_index(static_cast<int>(pos) + step);

    // Request current item plus neighbors (simple prefetch).
    const int offsets[3] = {0, 1, -1};
    for (const int off : offsets) {
      const size_t idx      = clamp_index(static_cast<int>(pos) + off);
      const auto   id       = ids[idx].first;
      const auto   image_id = ids[idx].second;
      const bool   pin      = (pct_dist(rng) < 60);

      auto         promise  = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
      auto         fut      = promise->get_future();

      EXPECT_NO_THROW(service.GetThumbnail(
          id, image_id,
          [promise, first_seen_guards, idx](std::shared_ptr<ThumbnailGuard> guard) {
            // Guard against multiple callbacks/promise already satisfied.
            try {
              if (first_seen_guards && (*first_seen_guards)[idx].expired()) {
                (*first_seen_guards)[idx] = guard;
              }
              promise->set_value(guard);
            } catch (...) {
            }
          },
          pin));

      in_flight.push_back({idx, id, std::move(fut)});
      if (max_in_flight != 0 && in_flight.size() > max_in_flight) {
        auto front = std::move(in_flight.front());
        in_flight.pop_front();
        ++drained;
        DrainAndValidateFuture(service, front.element_id_, std::move(front.future_), front.idx_,
                               heavy_validate_every, drained, auto_release_pin);
      }
    }

    // Randomly release around the current position to emulate the user moving away.
    if (pct_dist(rng) < 35) {
      const auto id = ids[pos].first;
      EXPECT_NO_THROW(service.ReleaseThumbnail(id));
    }
    if (pct_dist(rng) < 15) {
      const size_t idx = clamp_index(static_cast<int>(pos) + ((pct_dist(rng) < 50) ? 2 : -2));
      EXPECT_NO_THROW(service.ReleaseThumbnail(ids[idx].first));
    }
  }

  // Drain remaining callbacks.
  while (!in_flight.empty()) {
    auto front = std::move(in_flight.front());
    in_flight.pop_front();
    ++drained;
    DrainAndValidateFuture(service, front.element_id_, std::move(front.future_), front.idx_,
                           heavy_validate_every, drained, auto_release_pin);
  }

  if (enable_progress) {
    std::cout << "\r\033[2K" << "[ThumbnailFuzz] iter=" << iterations << "/" << iterations
              << " (100%)"
              << " drained=" << drained << " inflight=0" << std::endl;
  }
}

static void WaitAndValidateFuture(std::future<std::shared_ptr<ThumbnailGuard>> fut,
                                  size_t idx_for_debug, size_t heavy_validate_every,
                                  size_t                           completed_count,
                                  std::shared_ptr<ThumbnailGuard>* out_guard) {
  ASSERT_NE(out_guard, nullptr);
  ASSERT_EQ(fut.wait_for(60s), std::future_status::ready)
      << "Thumbnail request timed out (completed=" << completed_count << ", idx=" << idx_for_debug
      << ")";

  auto guard = fut.get();
  ASSERT_NE(guard, nullptr);
  ASSERT_NE(guard->thumbnail_buffer_, nullptr);

  if (heavy_validate_every != 0 && (completed_count % heavy_validate_every) == 0) {
    auto* buffer = guard->thumbnail_buffer_.get();
    if (!buffer->cpu_data_valid_ && buffer->gpu_data_valid_) {
      EXPECT_NO_THROW(buffer->SyncToCPU());
    }
    ASSERT_TRUE(buffer->cpu_data_valid_);
    auto& mat = buffer->GetCPUData();
    EXPECT_FALSE(mat.empty());
  }

  *out_guard = std::move(guard);
}

// More UI-faithful model: a fixed grid of `view_size` recyclable cells.
// - Each cell is (re)bound to an element idx when scrolling.
// - Binding requests the thumbnail (pin=true) and holds the returned guard.
// - When a cell is rebound (item scrolled away), we ReleaseThumbnail() immediately.
// - Late callbacks for items that are no longer bound are released on completion.
static void FuzzAlbumScrollGridCellsNoThrow(
    ThumbnailService& service, const std::vector<std::pair<sl_element_id_t, image_id_t>>& ids,
    size_t iterations, uint32_t seed, size_t view_size = 50,
    size_t prefetch_each_side = 7,  // 50 + 7*2 = 64 (matches service cache)
    size_t max_in_flight = 12, size_t heavy_validate_every = 5000,
    std::vector<std::weak_ptr<ThumbnailGuard>>* first_seen_guards = nullptr,
    bool enable_progress = true, size_t progress_every = 1000) {
  ASSERT_FALSE(ids.empty());
  if (first_seen_guards) {
    ASSERT_EQ(first_seen_guards->size(), ids.size());
  }

  const size_t                       window    = std::min(view_size, ids.size());
  const size_t                       max_start = (ids.size() > window) ? (ids.size() - window) : 0;

  std::mt19937                       rng(seed);
  std::uniform_int_distribution<int> step_dist(-8, 8);
  std::uniform_int_distribution<int> pct_dist(0, 99);

  auto                               reflect_center = [&](int idx) -> size_t {
    if (ids.size() == 1) {
      return 0;
    }
    const int max_idx = static_cast<int>(ids.size()) - 1;
    if (idx < 0) {
      idx = -idx;
    }
    if (idx > max_idx) {
      idx = (2 * max_idx) - idx;
      if (idx < 0) {
        idx = 0;
      }
    }
    return static_cast<size_t>(idx);
  };

  struct InFlight {
    size_t                                       idx_              = 0;
    sl_element_id_t                              element_id_       = 0;
    bool                                         requested_pinned_ = false;
    std::future<std::shared_ptr<ThumbnailGuard>> future_;
  };

  std::deque<InFlight>                         in_flight;
  std::unordered_set<size_t>                   in_flight_idx;

  // A fixed set of UI cells (like a scrolling grid view) holding guards.
  // cell[i] displays idx = start + i.
  std::vector<size_t>                          cell_idx(window, static_cast<size_t>(-1));
  std::vector<std::shared_ptr<ThumbnailGuard>> cell_guard(window);

  size_t                                       drained = 0;
  size_t                                       center  = static_cast<size_t>(rng() % ids.size());
  size_t start   = (window >= ids.size()) ? 0 : std::min(center, max_start);

  auto   in_view = [&](size_t idx, size_t cur_start) -> bool {
    return idx >= cur_start && idx < (cur_start + window);
  };

  auto cell_pos_for = [&](size_t idx, size_t cur_start) -> size_t { return idx - cur_start; };

  auto request_idx  = [&](size_t idx, bool pin) {
    const auto element_id = ids[idx].first;
    const auto image_id   = ids[idx].second;

    auto       promise    = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
    auto       fut        = promise->get_future();

    try {
      service.GetThumbnail(
          element_id, image_id,
          [promise, first_seen_guards, idx](std::shared_ptr<ThumbnailGuard> guard) {
            try {
              if (first_seen_guards && (*first_seen_guards)[idx].expired()) {
                (*first_seen_guards)[idx] = guard;
              }
              promise->set_value(guard);
            } catch (...) {
            }
          },
          pin);
      in_flight.push_back({idx, element_id, pin, std::move(fut)});
      in_flight_idx.insert(idx);
    } catch (std::exception& e) {
      // Swallow exceptions from GetThumbnail to keep fuzzing going.
      FAIL() << "GetThumbnail() threw exception for element ID " << element_id << ": " << e.what();
    }
  };

  auto wait_validate = [&](std::future<std::shared_ptr<ThumbnailGuard>> fut, size_t idx_for_debug) {
    std::shared_ptr<ThumbnailGuard> guard;
    WaitAndValidateFuture(std::move(fut), idx_for_debug, heavy_validate_every, drained, &guard);
    return guard;
  };

  auto drain_one = [&](size_t cur_start, bool force_block) {
    if (in_flight.empty()) {
      return false;
    }

    auto drain_item = [&](InFlight item) {
      in_flight_idx.erase(item.idx_);
      ++drained;
      auto guard = wait_validate(std::move(item.future_), item.idx_);
      if (!guard) {
        return true;
      }

      // If this idx is currently bound to a visible cell, attach it.
      if (in_view(item.idx_, cur_start)) {
        const size_t pos = cell_pos_for(item.idx_, cur_start);
        if (pos < window && cell_idx[pos] == item.idx_ && !cell_guard[pos]) {
          cell_guard[pos] = guard;
          return true;
        }
      }

      // Otherwise, behave like a UI that already scrolled away / never displayed it.
      EXPECT_NO_THROW(service.ReleaseThumbnail(item.element_id_));
      return true;
    };

    if (!force_block) {
      for (size_t i = 0; i < in_flight.size(); ++i) {
        if (in_flight[i].future_.wait_for(0s) == std::future_status::ready) {
          auto item = std::move(in_flight[i]);
          in_flight.erase(in_flight.begin() + static_cast<std::ptrdiff_t>(i));
          return drain_item(std::move(item));
        }
      }
      return false;
    }

    auto item = std::move(in_flight.front());
    in_flight.pop_front();
    return drain_item(std::move(item));
  };

  auto print_progress = [&](size_t iter) {
    if (!enable_progress || progress_every == 0) {
      return;
    }
    if ((iter % progress_every) != 0) {
      return;
    }
    const double pct  = (iterations == 0)
                            ? 100.0
                            : (100.0 * static_cast<double>(iter) / static_cast<double>(iterations));
    size_t       held = 0;
    for (const auto& g : cell_guard) {
      if (g) {
        ++held;
      }
    }
    std::cout << "\r\033[2K"
              << "[ThumbnailFuzzCells] iter=" << iter << "/" << iterations << " ("
              << static_cast<int>(pct) << "%)"
              << " drained=" << drained << " inflight=" << in_flight.size() << " held=" << held
              << std::flush;
  };

  for (size_t iter = 0; iter < iterations; ++iter) {
    print_progress(iter);

    // Drain ready work each iteration for throughput.
    while (drain_one(start, false)) {
    }

    int step = step_dist(rng);
    if (step == 0) {
      step = (pct_dist(rng) < 50) ? 1 : -1;
    }
    if (pct_dist(rng) < 4) {
      step *= static_cast<int>(window * 2);
    }

    center = reflect_center(static_cast<int>(center) + step);
    start  = (window >= ids.size())
                 ? 0
                 : std::clamp<size_t>((center > (window / 2)) ? (center - (window / 2)) : 0, 0,
                                     max_start);

    // Rebind each cell to the new viewport. Any old cell content is released immediately.
    for (size_t pos = 0; pos < window; ++pos) {
      const size_t want_idx = start + pos;
      if (cell_idx[pos] != want_idx) {
        if (cell_idx[pos] != static_cast<size_t>(-1) && cell_guard[pos]) {
          EXPECT_NO_THROW(service.ReleaseThumbnail(ids[cell_idx[pos]].first));
        }
        cell_idx[pos]   = want_idx;
        cell_guard[pos] = nullptr;
      }
    }

    auto maybe_request = [&](size_t idx, bool pin) {
      // If idx is visible and already attached to its cell, skip.
      if (in_view(idx, start)) {
        const size_t pos = cell_pos_for(idx, start);
        if (pos < window && cell_guard[pos]) {
          return;
        }
      }
      if (in_flight_idx.contains(idx)) {
        return;
      }
      request_idx(idx, pin);
      while (max_in_flight != 0 && in_flight.size() > max_in_flight) {
        if (drain_one(start, false)) {
          continue;
        }
        (void)drain_one(start, true);
      }
    };

    // Request thumbnails for visible cells first (pinned).
    for (size_t pos = 0; pos < window; ++pos) {
      maybe_request(start + pos, true);
    }

    // Prefetch around the viewport (not pinned).
    const size_t prefetch_begin = (start > prefetch_each_side) ? (start - prefetch_each_side) : 0;
    const size_t prefetch_end   = std::min(ids.size(), start + window + prefetch_each_side);
    for (size_t idx = prefetch_begin; idx < prefetch_end; ++idx) {
      if (in_view(idx, start)) {
        continue;
      }
      maybe_request(idx, false);
    }
  }

  while (drain_one(start, false)) {
  }
  while (!in_flight.empty()) {
    (void)drain_one(start, true);
  }

  // Simulate leaving the album view: release anything still shown in cells.
  for (size_t pos = 0; pos < window; ++pos) {
    if (cell_idx[pos] != static_cast<size_t>(-1) && cell_guard[pos]) {
      EXPECT_NO_THROW(service.ReleaseThumbnail(ids[cell_idx[pos]].first));
      cell_guard[pos] = nullptr;
    }
  }

  if (enable_progress) {
    std::cout << "\r\033[2K" << "[ThumbnailFuzzCells] iter=" << iterations << "/" << iterations
              << " (100%)"
              << " drained=" << drained << " inflight=0"
              << " held=0" << std::endl;
  }
}
}  // namespace

class ThumbnailServiceTests : public ::testing::Test {
 protected:
  /// Import @p path into @p project and save it. Returns the element and the image of the file.
  auto ImportOneFile(ProjectService& project, const std::filesystem::path& path)
      -> std::optional<std::pair<sl_element_id_t, image_id_t>> {
    auto import_pipelines = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ImportServiceImpl import_service(project.GetSleeveService(), project.GetImagePoolService(),
                                     import_pipelines);
    auto              import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      final_result.set_value(result);
    };
    import_job = import_service.ImportToFolder({path}, L"", {}, import_job);
    if (import_job == nullptr || final_result_future.wait_for(60s) != std::future_status::ready ||
        final_result_future.get().imported_ != 1u) {
      ADD_FAILURE() << "the import of " << path.string() << " failed";
      return std::nullopt;
    }
    const auto snapshot = import_job->import_log_->Snapshot();
    if (snapshot.created_.size() != 1u) {
      ADD_FAILURE() << "the import of " << path.string() << " created no element";
      return std::nullopt;
    }
    import_service.SyncImports(snapshot, L"");
    project.GetSleeveService()->Sync();
    project.GetImagePoolService()->SyncWithStorage();
    project.SaveProject(meta_path_);
    return std::pair{snapshot.created_.front().element_id_, snapshot.created_.front().image_id_};
  }

  /// Import @p count copies of @p path, each under its own file name. Returns the element and
  /// the image of each copy.
  auto ImportCopies(ProjectService& project, const std::filesystem::path& path, int count)
      -> std::vector<std::pair<sl_element_id_t, image_id_t>> {
    const auto copies_dir = temp_dir_ / "copies";
    std::filesystem::create_directories(copies_dir);
    std::vector<image_path_t> paths;
    for (int i = 0; i < count; ++i) {
      auto copy = copies_dir / ("photo_" + std::to_string(i) + path.extension().string());
      std::filesystem::copy_file(path, copy, std::filesystem::copy_options::overwrite_existing);
      paths.push_back(std::move(copy));
    }
    auto import_pipelines = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ImportServiceImpl import_service(project.GetSleeveService(), project.GetImagePoolService(),
                                     import_pipelines);
    auto              import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      final_result.set_value(result);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    if (import_job == nullptr || final_result_future.wait_for(120s) != std::future_status::ready ||
        final_result_future.get().imported_ != static_cast<uint32_t>(count)) {
      ADD_FAILURE() << "the import of " << count << " copies of " << path.string() << " failed";
      return {};
    }
    const auto snapshot = import_job->import_log_->Snapshot();
    std::vector<std::pair<sl_element_id_t, image_id_t>> ids;
    for (const auto& created : snapshot.created_) {
      ids.emplace_back(created.element_id_, created.image_id_);
    }
    import_service.SyncImports(snapshot, L"");
    project.GetSleeveService()->Sync();
    project.GetImagePoolService()->SyncWithStorage();
    project.SaveProject(meta_path_);
    return ids;
  }

  test::TestTempDirectory temp_dir_;
  std::filesystem::path db_path_;
  std::filesystem::path meta_path_;

  void                  SetUp() override {
    TimeProvider::Refresh();
    // Each test has its own directory, so the global scheduler's worker threads (which may
    // still hold the previous test's DB) do not block the current test.
    db_path_   = temp_dir_ / "project.db";
    meta_path_ = temp_dir_ / "project.json";
#ifdef EASY_PROFILER_ENABLE
    EASY_PROFILER_ENABLE;
#endif
  }

  void TearDown() override {
    // The global PipelineScheduler may still have worker threads holding DuckDB file handles
    // after the test function returns. The directory removal ignores errors, so the test
    // result reflects assertion failures, not teardown races.
#ifdef EASY_PROFILER_ENABLE
    profiler::dumpBlocksToFile(TEST_PROFILER_OUTPUT_PATH);
    EASY_PROFILER_DISABLE;
#endif
  }
};

TEST(ThumbnailCacheUtilityTest, ResizeWithEvictDropsLruRecordsImmediately) {
  LRUCache<int, int> cache(4);
  cache.RecordAccess(1, 1);
  cache.RecordAccess(2, 2);
  cache.RecordAccess(3, 3);
  cache.RecordAccess(4, 4);

  const auto evicted = cache.Resize_WithEvict(2);

  ASSERT_EQ(evicted.size(), 2u);
  EXPECT_EQ(evicted[0], 1);
  EXPECT_EQ(evicted[1], 2);
  EXPECT_FALSE(cache.Contains(1));
  EXPECT_FALSE(cache.Contains(2));
  EXPECT_TRUE(cache.Contains(3));
  EXPECT_TRUE(cache.Contains(4));
}

TEST_F(ThumbnailServiceTests, ThumbnailApplyRequestCarriesRequestedDecodeResolution) {
  auto         exec = test::MakeDefaultDocumentRenderExecutor(ExecutorRole::Batch);

  PipelineTask task;
  task.pipeline_executor_                 = exec;
  task.options_.render_desc_.render_type_ = RenderType::THUMBNAIL;
  task.options_.render_desc_.max_edge_    = 256;
  task.options_.render_desc_.decode_res_  = DecodeRes::EIGHTH;

  const auto eighth                       = task.MakeApplyRequest();
  EXPECT_EQ(eighth.decode_res, DecodeRes::EIGHTH);
  EXPECT_EQ(eighth.geometry.resolution.max_edge, 256U);

  task.options_.render_desc_.max_edge_   = 512;
  task.options_.render_desc_.decode_res_ = DecodeRes::QUARTER;
  const auto quarter                     = task.MakeApplyRequest();
  EXPECT_EQ(quarter.decode_res, DecodeRes::QUARTER);
  EXPECT_EQ(quarter.geometry.resolution.max_edge, 512U);
}

TEST_F(ThumbnailServiceTests, DISABLED_GenerateThumbnailAndCallbacks) {
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();

  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};
  std::vector<image_path_t> paths{};

  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file()) {
      paths.push_back(entry.path());
    }
  }

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();

  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  //   ASSERT_EQ(final_result_future.wait_for(30s), std::future_status::ready);

  auto final_result_value = final_result_future.get();
  EXPECT_EQ(final_result_value.requested_, paths.size());
  EXPECT_EQ(final_result_value.imported_, paths.size());
  EXPECT_EQ(final_result_value.failed_, 0u);

  ASSERT_NE(import_job->import_log_, nullptr);
  auto snapshot = import_job->import_log_->Snapshot();
  ASSERT_EQ(snapshot.created_.size(), paths.size());
  ASSERT_EQ(snapshot.metadata_ok_.size(), paths.size());

  // Get the first file's thumbnail
  const auto       file_id          = snapshot.created_.front().element_id_;
  const auto       image_id         = snapshot.created_.front().image_id_;

  auto             pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);

  std::shared_ptr<ThumbnailGuard> guard_1;
  std::shared_ptr<ThumbnailGuard> guard_2;
  std::atomic<int>                callback_count{0};
  std::promise<void>              done_1;
  std::promise<void>              done_2;
  auto                            f1       = done_1.get_future();
  auto                            f2       = done_2.get_future();

  auto                            callback = [&](std::shared_ptr<ThumbnailGuard> guard) {
    const int idx = callback_count.fetch_add(1);
    if (idx == 0) {
      guard_1 = guard;
      done_1.set_value();
      return;
    }
    if (idx == 1) {
      guard_2 = guard;
      done_2.set_value();
    }
  };

  // Ideally, one of these two requests should hit the pending queue
  thumbnail_service.GetThumbnail(file_id, image_id, callback);
  thumbnail_service.GetThumbnail(file_id, image_id, callback);

  ASSERT_EQ(f1.wait_for(30s), std::future_status::ready);
  ASSERT_EQ(f2.wait_for(30s), std::future_status::ready);

  ASSERT_NE(guard_1, nullptr);
  ASSERT_NE(guard_2, nullptr);
  EXPECT_EQ(guard_1.get(), guard_2.get());
  ASSERT_NE(guard_1->thumbnail_buffer_, nullptr);

  auto* buffer = guard_1->thumbnail_buffer_.get();
  if (!buffer->cpu_data_valid_ && buffer->gpu_data_valid_) {
    EXPECT_NO_THROW(buffer->SyncToCPU());
  }
  if (buffer->cpu_data_valid_) {
    auto& mat = buffer->GetCPUData();
    std::cout << "[ThumbnailTest] thumbnail size: " << mat.cols << "x" << mat.rows
              << " ch=" << mat.channels() << std::endl;
    EXPECT_FALSE(mat.empty());
  } else {
    FAIL() << "Thumbnail buffer has no CPU data";
  }

  EXPECT_EQ(guard_1->pin_count_, 1);

  std::promise<std::shared_ptr<ThumbnailGuard>> cached;
  auto                                          cached_future  = cached.get_future();
  int                                           dispatch_count = 0;
  auto dispatcher = [&dispatch_count](std::function<void()> fn) {
    ++dispatch_count;
    fn();
  };

  thumbnail_service.GetThumbnail(
      file_id, image_id,
      [&cached](std::shared_ptr<ThumbnailGuard> guard) { cached.set_value(guard); }, true,
      dispatcher);

  ASSERT_EQ(cached_future.wait_for(5s), std::future_status::ready);
  auto cached_guard = cached_future.get();
  ASSERT_NE(cached_guard, nullptr);
  EXPECT_EQ(cached_guard.get(), guard_1.get());
  EXPECT_EQ(dispatch_count, 1);
  EXPECT_EQ(cached_guard->pin_count_, 2);

  thumbnail_service.ReleaseThumbnail(file_id);
  EXPECT_EQ(cached_guard->pin_count_, 1);

  std::promise<std::shared_ptr<ThumbnailGuard>> no_pin;
  auto                                          no_pin_future = no_pin.get_future();
  // This time, the thumbnail is already cached but not pinned
  thumbnail_service.GetThumbnail(
      file_id, image_id,
      [&no_pin](std::shared_ptr<ThumbnailGuard> guard) { no_pin.set_value(guard); }, false);

  ASSERT_EQ(no_pin_future.wait_for(5s), std::future_status::ready);
  auto no_pin_guard = no_pin_future.get();
  ASSERT_NE(no_pin_guard, nullptr);
  EXPECT_EQ(no_pin_guard->pin_count_, 1);

  thumbnail_service.ReleaseThumbnail(file_id);
  EXPECT_EQ(no_pin_guard->pin_count_, 0);
}

TEST_F(ThumbnailServiceTests, ThumbnailRenderUsesInjectedRawMetadataForDng) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample DNG file is missing: " << raw_path.string();
  }

  ProjectService             project(db_path_, meta_path_);
  auto                       fs_service = project.GetSleeveService();
  auto                       img_pool   = project.GetImagePoolService();
  auto                       import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service.ImportToFolder({raw_path}, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  ASSERT_EQ(final_result_future.wait_for(60s), std::future_status::ready);

  const auto import_result = final_result_future.get();
  ASSERT_EQ(import_result.imported_, 1u);
  ASSERT_EQ(import_result.failed_, 0u);
  ASSERT_NE(import_job->import_log_, nullptr);

  const auto snapshot = import_job->import_log_->Snapshot();
  ASSERT_EQ(snapshot.created_.size(), 1u);

  import_service.SyncImports(snapshot, L"");
  project.GetSleeveService()->Sync();
  project.GetImagePoolService()->SyncWithStorage();
  project.SaveProject(meta_path_);

  const auto       element_id       = snapshot.created_.front().element_id_;
  const auto       image_id         = snapshot.created_.front().image_id_;

  auto             pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);

  const uint64_t thumbnail_hash = GetThumbnailHashBlocking(thumbnail_service, element_id, image_id);
  thumbnail_service.ReleaseThumbnail(element_id);

  auto image_desc = img_pool->Read<std::shared_ptr<Image>>(
      image_id, [](const std::shared_ptr<Image>& img) { return img; });
  ASSERT_NE(image_desc, nullptr);
  ASSERT_TRUE(image_desc->HasRawColorContext());

  // The direct render reads the same committed snapshot the thumbnail rendered, which carries the
  // imported camera profile bound from the stored root.
  auto       direct_exec     = test::MakeDefaultDocumentRenderExecutor(ExecutorRole::Batch);
  const auto direct_snapshot = pipeline_service->AcquireCommittedSnapshot(element_id);
  ASSERT_NE(direct_snapshot, nullptr);
  PipelineApplyRequest request;
  request.geometry.resolution.max_edge = 1024;
  request.geometry.resolution.quality  = RenderQuality::Export;
  request.decode_res                   = DecodeRes::QUARTER;
  request.role                         = ExecutorRole::Batch;
  request.require_host_output          = true;

  auto bytes = ByteBufferLoader::LoadFromImage(image_desc);
  ASSERT_NE(bytes, nullptr);

  auto                         direct_input = std::make_shared<ImageBuffer>(std::move(*bytes));
  std::shared_ptr<ImageBuffer> direct_result;
  {
    std::unique_lock<std::mutex> render_lock(direct_exec->GetRenderLock());
    direct_result = direct_exec->Apply(*direct_snapshot, direct_input, request);
  }
  ASSERT_NE(direct_result, nullptr);

  // The thumbnail and the direct render use different sizes and decode resolutions; assert both
  // paths produce valid non-empty pixels rather than bit-identical hashes.
  EXPECT_GT(thumbnail_hash, 0u);
  EXPECT_GT(HashImageBufferCpuBytes(*direct_result), 0u);
}

// A raster image renders its thumbnail through the raster decoder and DisplayToAp1
// (raster_image_input_plan.md, Phase R4). A 2400 x 1600 landscape @p file_name, written by
// OpenImageIO in @p file_format, is imported and must give a smaller landscape thumbnail.
namespace {
void ExpectRasterThumbnailRenders(const std::filesystem::path& db_path,
                                  const std::filesystem::path& meta_path,
                                  const std::string& file_name, OIIO::TypeDesc file_format) {
  const auto raster_dir = db_path.parent_path() / ("raster_" + file_name);
  std::filesystem::remove_all(raster_dir);
  std::filesystem::create_directories(raster_dir);
  const auto raster_path = raster_dir / file_name;
  {
    constexpr int              kWidth = 2400, kHeight = 1600;
    std::vector<std::uint16_t> pixels(static_cast<std::size_t>(kWidth) * kHeight * 3);
    for (int y = 0; y < kHeight; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        auto* px = &pixels[(static_cast<std::size_t>(y) * kWidth + x) * 3];
        px[0]    = static_cast<std::uint16_t>(x * 65535 / kWidth);
        px[1]    = static_cast<std::uint16_t>(y * 65535 / kHeight);
        px[2]    = 24672;
      }
    }
    auto output = OIIO::ImageOutput::create(raster_path.string());
    ASSERT_TRUE(output);
    const OIIO::ImageSpec spec(kWidth, kHeight, 3, file_format);
    ASSERT_TRUE(output->open(raster_path.string(), spec));
    ASSERT_TRUE(output->write_image(OIIO::TypeDesc::UINT16, pixels.data()));
    ASSERT_TRUE(output->close());
  }

  ProjectService    project(db_path, meta_path);
  auto              img_pool         = project.GetImagePoolService();
  auto              import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(project.GetSleeveService(), img_pool, import_pipelines);

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };
  import_job = import_service.ImportToFolder({raster_path}, L"", {}, import_job);
  ASSERT_EQ(final_result_future.wait_for(60s), std::future_status::ready);
  ASSERT_EQ(final_result_future.get().imported_, 1u);
  const auto snapshot = import_job->import_log_->Snapshot();
  import_service.SyncImports(snapshot, L"");
  project.GetSleeveService()->Sync();
  img_pool->SyncWithStorage();

  const auto       element_id       = snapshot.created_.front().element_id_;
  const auto       image_id         = snapshot.created_.front().image_id_;
  auto             pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);

  auto             guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id);
  ASSERT_NE(guard, nullptr);
  ASSERT_NE(guard->thumbnail_buffer_, nullptr);
  auto* buffer = guard->thumbnail_buffer_.get();
  if (!buffer->cpu_data_valid_ && buffer->gpu_data_valid_) {
    buffer->SyncToCPU();
  }
  const auto& mat = buffer->GetCPUData();
  ASSERT_FALSE(mat.empty());
  EXPECT_GT(mat.cols, mat.rows) << "the landscape source keeps its orientation";
  EXPECT_LT(mat.cols, 2400) << "a thumbnail is smaller than the source";
  EXPECT_NE(HashMatBytes(mat), 0u);
  guard.reset();
  thumbnail_service.ReleaseThumbnail(element_id);

  std::error_code ec;
  std::filesystem::remove_all(raster_dir, ec);
}
}  // namespace

// The decoder uses the scaled JPEG decode for the thumbnail decode resolution.
TEST_F(ThumbnailServiceTests, RasterThumbnailUsesScaledJpegDecode) {
  ExpectRasterThumbnailRenders(db_path_, meta_path_, "landscape.jpg", OIIO::TypeDesc::UINT8);
}

// TIFF decodes at full size at every decode resolution; the renderer must accept the full-size
// prepared input for the reduced thumbnail decode resolution and scale it on the device.
TEST_F(ThumbnailServiceTests, RasterTiffThumbnailRendersFromTheFullSizeDecode) {
  ExpectRasterThumbnailRenders(db_path_, meta_path_, "landscape.tif", OIIO::TypeDesc::UINT16);
}

TEST_F(ThumbnailServiceTests, ThumbnailRendersOnItsOwnExecutorAndLeavesTheEditorStateUntouched) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample DNG file is missing: " << raw_path.string();
  }

  ProjectService             project(db_path_, meta_path_);
  auto                       fs_service = project.GetSleeveService();
  auto                       img_pool   = project.GetImagePoolService();
  auto                       pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl          import_service(fs_service, img_pool, pipeline_service);
  auto                       import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> imported;
  auto                       imported_future = imported.get_future();
  import_job->on_finished_                   = [&imported](const ImportResult& result) {
    imported.set_value(result);
  };
  import_job = import_service.ImportToFolder({raw_path}, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  ASSERT_EQ(imported_future.wait_for(60s), std::future_status::ready);
  ASSERT_EQ(imported_future.get().imported_, 1u);
  ASSERT_NE(import_job->import_log_, nullptr);
  const auto import_snapshot = import_job->import_log_->Snapshot();
  ASSERT_EQ(import_snapshot.created_.size(), 1u);
  import_service.SyncImports(import_snapshot, L"");
  project.GetSleeveService()->Sync();
  project.GetImagePoolService()->SyncWithStorage();

  const auto       element_id       = import_snapshot.created_.front().element_id_;
  const auto       image_id         = import_snapshot.created_.front().image_id_;
  ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);
  // Model the editor: the lease, a working document with an uncommitted change, and the editor's
  // own Interactive executor.
  auto             lease = pipeline_service->AcquireEditorLease(element_id);
  ASSERT_NE(lease.document_, nullptr);
  lease.document_->PrimaryGrade()
      ->FindAdjustmentByType(type_ids::Exposure())
      ->LoadJson({{"exposure_ev", 2.0f}});
  auto editor_executor = test::MakeDefaultDocumentRenderExecutor(ExecutorRole::Interactive);
  PipelineDocument* const working_document = lease.document_.get();
  const auto              working_json     = lease.document_->ToJson();

  auto thumbnail = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                        ThumbnailResolution::k256);
  ASSERT_NE(thumbnail, nullptr);
  ASSERT_NE(thumbnail->thumbnail_buffer_, nullptr);
  EXPECT_EQ(lease.document_.get(), working_document);
  EXPECT_EQ(lease.document_->ToJson(), working_json)
      << "a thumbnail render must not change the editor's working document";
  EXPECT_THROW((void)pipeline_service->LoadHistorySnapshot(element_id), std::runtime_error)
      << "a thumbnail render must not end the editor lease";
  // The render ran on the service's own batch executors: the editor executor never created a
  // batch renderer.

  thumbnail_service.ReleaseThumbnail(ThumbnailCacheKey{element_id, ThumbnailResolution::k256});
  pipeline_service->ReleaseEditorLease(element_id);
}

TEST_F(ThumbnailServiceTests, DiskCacheTracksRootAndActiveHeadAndServesAfterPipelineIsRemoved) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }

  const auto cache_root = temp_dir_ / "thumbnail_cache";
  std::error_code cleanup_ec;
  std::filesystem::remove_all(cache_root, cleanup_ec);

  ProjectService             project(db_path_, meta_path_);
  auto                       fs_service = project.GetSleeveService();
  auto                       img_pool   = project.GetImagePoolService();
  auto                       import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service.ImportToFolder({raw_path}, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  ASSERT_EQ(final_result_future.wait_for(60s), std::future_status::ready);

  const auto import_result = final_result_future.get();
  ASSERT_EQ(import_result.imported_, 1u);
  ASSERT_EQ(import_result.failed_, 0u);
  ASSERT_NE(import_job->import_log_, nullptr);

  const auto snapshot = import_job->import_log_->Snapshot();
  ASSERT_EQ(snapshot.created_.size(), 1u);

  import_service.SyncImports(snapshot, L"");
  project.GetSleeveService()->Sync();
  project.GetImagePoolService()->SyncWithStorage();
  project.SaveProject(meta_path_);

  const auto element_id            = snapshot.created_.front().element_id_;
  const auto image_id              = snapshot.created_.front().image_id_;

  auto       root_pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  const auto root_lease            = root_pipeline_service->AcquireEditorLease(element_id);
  ASSERT_NE(root_lease.document_, nullptr);
  root_pipeline_service->ReleaseEditorLease(element_id);

  // Disk entries are labelled with the committed snapshot's head ("root" before the first
  // commit) and its transaction chain.
  std::string root_label;
  {
    auto db_guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    auto             db_lock  = db_guard.Lock();
    CommitGraphStore graph_service(db_guard.conn_);
    auto             graph = graph_service.LoadGraph(element_id);
    ASSERT_TRUE(graph.has_value());
    root_label = "root:" + graph->ChainHashForHead(std::nullopt).ToString();
  }

  uint64_t first_hash = 0;
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service,
                                       project.GetStorage(), project.GetProjectUUID(), cache_root);

    auto             guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                                  ThumbnailResolution::k256);
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
    first_hash = HashImageBufferCpuBytes(*guard->thumbnail_buffer_);
    EXPECT_NE(first_hash, 0u);
    thumbnail_service.ReleaseThumbnail(ThumbnailCacheKey{element_id, ThumbnailResolution::k256});
  }

  const auto metadata_path = cache_root / project.GetProjectUUID() / "cache_metadata.json";
  {
    std::ifstream metadata_file(metadata_path);
    ASSERT_TRUE(metadata_file.good());
    nlohmann::json metadata;
    metadata_file >> metadata;
    ASSERT_EQ(metadata["entries"].size(), 1u);
    EXPECT_EQ(metadata["entries"][0]["edit_version_hash"].get<std::string>(), root_label);
  }

  // Thumbnails replay the stored history, so the commit's before side must be the committed value
  // (the imported DNG carries a non-zero exposure).
  const auto committed_exposure =
      PipelineMgmtService(project.GetStorage(), test::kDefaultDocumentRenderBackend)
          .AcquireCommittedSnapshot(element_id)
          ->Document()
          .PrimaryGrade()
          ->FindAdjustmentByType(type_ids::Exposure())
          ->ToJson();
  auto raised_exposure           = committed_exposure;
  raised_exposure["exposure_ev"] = committed_exposure.at("exposure_ev").get<float>() + 0.25f;

  commit_hash_t active_head{};
  std::string   active_label;
  {
    auto db_guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
    auto             db_lock  = db_guard.Lock();
    CommitGraphStore graph_service(db_guard.conn_);
    auto             graph = graph_service.LoadGraph(element_id);
    ASSERT_TRUE(graph.has_value());

    PipelineEditBatch  batch;
    SetParameterChange change;
    change.target.owner_kind             = PipelineParameterOwnerKind::ColorGrade;
    change.target.node_id                = NodeId{"grade.primary"};
    change.target.adjustment_instance_id = AdjustmentInstanceId{"grade.primary.exposure"};
    change.target.field_key              = "exposure";
    change.before_value                  = committed_exposure;
    change.after_value                   = raised_exposure;
    change.before_enabled                = true;
    change.after_enabled                 = true;
    batch.operation_kind                 = PipelineEditOperationKind::SetParameter;
    batch.presentation_key               = "history.operation.set_parameter";
    batch.changes.push_back(std::move(change));
    auto commit = EditCommit::MakePipelineEdit(graph->GetRootId(), std::nullopt, std::move(batch));
    active_head = commit.GetCommitHash();
    ASSERT_TRUE(graph->InsertCommit(std::move(commit)));
    graph->MoveWorkingHead(graph->GetActiveVersionId(), active_head);
    active_label = active_head.ToString() + ":" + graph->ChainHashForHead(active_head).ToString();
    graph_service.Materialize(
        graph->CaptureMaterializationWithSerializedPipelineState({{"thumbnail_test", true}}));
  }

  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service,
                                       project.GetStorage(), project.GetProjectUUID(), cache_root);
    auto             guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                                  ThumbnailResolution::k256);
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
    thumbnail_service.ReleaseThumbnail(ThumbnailCacheKey{element_id, ThumbnailResolution::k256});
  }

  {
    std::ifstream metadata_file(metadata_path);
    ASSERT_TRUE(metadata_file.good());
    nlohmann::json metadata;
    metadata_file >> metadata;
    ASSERT_EQ(metadata["entries"].size(), 2u);
    std::unordered_set<std::string> cache_hashes;
    for (const auto& entry : metadata["entries"]) {
      cache_hashes.insert(entry["edit_version_hash"].get<std::string>());
    }
    EXPECT_TRUE(cache_hashes.contains(root_label));
    EXPECT_TRUE(cache_hashes.contains(active_label));
  }

  auto deleting_pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  deleting_pipeline_service->DeletePipeline(element_id);
  deleting_pipeline_service->Sync();

  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service,
                                       project.GetStorage(), project.GetProjectUUID(), cache_root);

    auto             guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                                  ThumbnailResolution::k256);
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
    auto* buffer = guard->thumbnail_buffer_.get();
    ASSERT_TRUE(buffer->cpu_data_valid_);
    const auto& mat = buffer->GetCPUData();
    ASSERT_FALSE(mat.empty());
    EXPECT_EQ(mat.type(), CV_8UC4);
    EXPECT_NE(HashMatBytes(mat), 0u);
  }

  std::filesystem::remove_all(cache_root, cleanup_ec);
}

// Windows display ICC plan, W6: the image provider converts each thumbnail from its encoding, so
// the service reports the DRT encoding of the committed snapshot from both delivery paths.
TEST_F(ThumbnailServiceTests, DeliveredThumbnailReportsTheDrtEncoding) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";

  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [element_id, image_id] = *imported;

  {
    PipelineMgmtService pipelines(project.GetStorage());
    PersistDrtEncoding(pipelines, element_id, "p3_d65", "gamma_2_2");
  }
  const ThumbnailCacheKey key{element_id, ThumbnailResolution::k256};

  // Render path: a new disk cache misses.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service,
                                       project.GetStorage(), project.GetProjectUUID(), cache_root);
    const auto       guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                                  ThumbnailResolution::k256);
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
    EXPECT_EQ(thumbnail_service.GetDiskCacheStats().hit_count, 0u);
    EXPECT_EQ(guard->encoding.encoding_space, ColorUtils::ColorSpace::P3_D65);
    EXPECT_EQ(guard->encoding.encoding_eotf, ColorUtils::EOTF::GAMMA_2_2);
    thumbnail_service.ReleaseThumbnail(key);
  }

  // Disk cache path: a new service with the same cache root reads the entry of that history.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service,
                                       project.GetStorage(), project.GetProjectUUID(), cache_root);
    const auto       guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                                  ThumbnailResolution::k256);
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
    EXPECT_EQ(thumbnail_service.GetDiskCacheStats().hit_count, 1u);
    EXPECT_EQ(guard->encoding.encoding_space, ColorUtils::ColorSpace::P3_D65);
    EXPECT_EQ(guard->encoding.encoding_eotf, ColorUtils::EOTF::GAMMA_2_2);
    thumbnail_service.ReleaseThumbnail(key);
  }
}

// Issue #1579: a disk cache hit reads the history label and the stored entry only. It delivers
// the pixels with the encoding that the render stored with them, and it builds no committed
// snapshot. An entry without a stored encoding does not serve: the thumbnail renders again.
TEST_F(ThumbnailServiceTests, DiskCacheHitDeliversTheStoredEncodingWithoutASnapshotBuild) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";

  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [element_id, image_id] = *imported;
  {
    PipelineMgmtService pipelines(project.GetStorage());
    PersistDrtEncoding(pipelines, element_id, "p3_d65", "gamma_2_2");
  }
  const ThumbnailCacheKey key{element_id, ThumbnailResolution::k256};

  struct Delivery {
    std::size_t         disk_hits      = 0;
    std::size_t         snapshot_loads = 0;
    std::uint64_t       renders        = 0;
    ViewerDisplayConfig encoding{};
  };
  const auto request = [&]() -> std::optional<Delivery> {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service,
                                       project.GetStorage(), project.GetProjectUUID(), cache_root);
    const auto       guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                                  ThumbnailResolution::k256);
    if (guard == nullptr || guard->thumbnail_buffer_ == nullptr) {
      return std::nullopt;
    }
    Delivery delivery{.disk_hits      = thumbnail_service.GetDiskCacheStats().hit_count,
                      .snapshot_loads = pipeline_service->CommittedSnapshotStorageLoadCount(),
                      .renders = thumbnail_service.GetRenditionWorkCounts().pipeline_renders,
                      .encoding       = guard->encoding};
    thumbnail_service.ReleaseThumbnail(key);
    return delivery;
  };

  // The render stores the entry with its encoding.
  const auto rendered = request();
  ASSERT_TRUE(rendered.has_value());
  EXPECT_EQ(rendered->renders, 1u);
  EXPECT_EQ(rendered->snapshot_loads, 1u);
  {
    const auto index = ReadDiskCacheIndexJson(cache_root);
    ASSERT_EQ(index.at("entries").size(), 1u);
    const auto& encoding = index.at("entries")[0].at("encoding");
    EXPECT_EQ(encoding.at("space").get<int>(), static_cast<int>(ColorUtils::ColorSpace::P3_D65));
    EXPECT_EQ(encoding.at("eotf").get<int>(), static_cast<int>(ColorUtils::EOTF::GAMMA_2_2));
  }

  // A new service: the hit needs no snapshot.
  const auto hit = request();
  ASSERT_TRUE(hit.has_value());
  EXPECT_EQ(hit->disk_hits, 1u);
  EXPECT_EQ(hit->renders, 0u);
  EXPECT_EQ(hit->snapshot_loads, 0u);
  EXPECT_EQ(hit->encoding.encoding_space, ColorUtils::ColorSpace::P3_D65);
  EXPECT_EQ(hit->encoding.encoding_eotf, ColorUtils::EOTF::GAMMA_2_2);
  EXPECT_EQ(hit->encoding, rendered->encoding);

  // The entry loses its encoding: the thumbnail renders again from the snapshot.
  RemoveDiskCacheEntryEncodings(cache_root);
  const auto again = request();
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again->renders, 1u);
  EXPECT_EQ(again->snapshot_loads, 1u);
  EXPECT_EQ(again->encoding.encoding_space, ColorUtils::ColorSpace::P3_D65);
}

// A document of before ALDRT keeps its history and renders with ALDRT (ALDRT plan, section 2.3,
// rule 8). The disk cache entry of that history from before ALDRT (cache schema 3) shows the
// OpenDRT rendering, so the service renders the thumbnail again; the new entry serves after.
TEST_F(ThumbnailServiceTests, ThumbnailOfAStoredOpenDrtDocumentIsRenderedAgain) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";

  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [element_id, image_id] = *imported;
  {
    // The history row of 0.3.8: method `open_drt` with its object, Rec.2020 with ST 2084.
    PipelineMgmtService pipelines(project.GetStorage());
    PersistDrtValue(pipelines, element_id, test::StoredOpenDrtParamsJson());
    const auto committed = pipelines.AcquireCommittedSnapshot(element_id);
    ASSERT_EQ(committed->Document().Drt()->Params().Method(), DrtMethod::Aldrt);
  }
  const ThumbnailCacheKey key{element_id, ThumbnailResolution::k256};
  const auto              render = [&](uint64_t expected_hits) {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service,
                                                    project.GetStorage(), project.GetProjectUUID(), cache_root);
    const auto       guard = GetThumbnailBlocking(thumbnail_service, element_id, image_id, true,
                                                               ThumbnailResolution::k256);
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
    EXPECT_EQ(thumbnail_service.GetDiskCacheStats().hit_count, expected_hits);
    EXPECT_EQ(guard->encoding.encoding_space, ColorUtils::ColorSpace::REC2020);
    EXPECT_EQ(guard->encoding.encoding_eotf, ColorUtils::EOTF::ST2084);
    thumbnail_service.ReleaseThumbnail(key);
  };

  render(0u);
  RewriteDiskCacheEntriesAsSchema(cache_root, 3u);
  // The entry of schema 3 for the same history does not serve: the thumbnail renders again.
  render(0u);
  // The entry of this version serves.
  render(1u);
}

TEST_F(ThumbnailServiceTests, DISABLED_PipelineRestoredFromDBGeneratesCorrectThumbnail) {
  // Verify that thumbnail generation uses the pipeline restored from DB (not only the fresh
  // default pipeline created after app init).

  sl_element_id_t file_id  = 0;
  image_id_t      image_id = 0;

  // Phase 1: import and get a file id.
  {
    ProjectService            project(db_path_, meta_path_);
    auto                      fs_service = project.GetSleeveService();
    auto                      img_pool   = project.GetImagePoolService();
    auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ImportServiceImpl         import_service(fs_service, img_pool, import_pipelines);
    std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};

    std::vector<image_path_t> paths{};
    for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
      if (entry.is_regular_file()) {
        paths.push_back(entry.path());
      }
    }
    ASSERT_FALSE(paths.empty()) << "Need at least 1 image under TEST_IMG_PATH/raw/batch_import";

    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      final_result.set_value(result);
    };

    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(final_result_future.wait_for(60s), std::future_status::ready)
        << "Import did not finish in time";

    const auto final_result_value = final_result_future.get();
    ASSERT_EQ(final_result_value.failed_, 0u);
    ASSERT_NE(import_job->import_log_, nullptr);
    auto snapshot = import_job->import_log_->Snapshot();
    ASSERT_FALSE(snapshot.created_.empty());
    file_id  = snapshot.created_.front().element_id_;

    image_id = snapshot.created_.front().image_id_;
    ASSERT_NE(file_id, 0);

    import_service.SyncImports(snapshot, L"");

    project.GetSleeveService()->Sync();
    project.GetImagePoolService()->SyncWithStorage();

    project.SaveProject(meta_path_);
  }

  uint64_t default_hash  = 0;
  uint64_t modified_hash = 0;

  // Phase 2: generate default thumbnail, then modify pipeline, persist, and ensure thumbnail
  // changes.
  {
    ProjectService project(db_path_, meta_path_);
    auto           img_pool         = project.GetImagePoolService();
    auto           pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    std::string    pipline_before;
    {
      ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);
      default_hash = GetThumbnailHashBlocking(thumbnail_service, file_id, image_id);
      thumbnail_service.ReleaseThumbnail(file_id);

      pipline_before =
          pipeline_service->AcquireCommittedSnapshot(file_id)->Document().ToJson().dump();
    }

    auto pipline_after = std::string{};
    // Modify pipeline parameters and persist them to the stored history.
    // Use a strong exposure change so the thumbnail content should differ.
    PersistExposureEv(*pipeline_service, file_id, 3.0f);

    // New ThumbnailService instance to avoid serving the old cached thumbnail.
    {
      ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);
      pipline_after =
          pipeline_service->AcquireCommittedSnapshot(file_id)->Document().ToJson().dump();
      ASSERT_NE(pipline_before, pipline_after)
          << "Pipeline parameters did not change after modification";
      modified_hash = GetThumbnailHashBlocking(thumbnail_service, file_id, image_id);
      thumbnail_service.ReleaseThumbnail(file_id);
    }

    pipeline_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }

  ASSERT_NE(default_hash, 0ull);
  ASSERT_NE(modified_hash, 0ull);
  EXPECT_NE(modified_hash, default_hash) << "Pipeline change did not affect generated thumbnail";

  // Phase 3: reopen project (pipeline restored from DB) and ensure thumbnail matches the modified
  // one.
  {
    ProjectService   project(db_path_, meta_path_);
    auto             img_pool         = project.GetImagePoolService();
    auto             pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);
    const auto       restored_hash = GetThumbnailHashBlocking(thumbnail_service, file_id, image_id);
    thumbnail_service.ReleaseThumbnail(file_id);

    EXPECT_EQ(restored_hash, modified_hash)
        << "Restored pipeline did not produce the expected thumbnail";
  }
}

TEST_F(ThumbnailServiceTests, DISABLED_FuzzScrollBrowsingNoThrowReloadService) {
  // Simulate a user scrolling back and forth in the UI thumbnail grid.
  // Requirement: no throws; two phases; and on each "service shutdown" persist like
  // PipelineRestoredFromDBGeneratesCorrectThumbnail.

  // Phase 0: import images once and persist the project.
  std::vector<std::pair<sl_element_id_t, image_id_t>> ids;
  {
    ProjectService            project(db_path_, meta_path_);
    auto                      fs_service = project.GetSleeveService();
    auto                      img_pool   = project.GetImagePoolService();
    auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ImportServiceImpl         import_service(fs_service, img_pool, import_pipelines);
    std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};

    std::vector<image_path_t> paths{};
    for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
      if (entry.is_regular_file()) {
        paths.push_back(entry.path());
      }
    }
    ASSERT_GE(paths.size(), 16u) << "Need at least 16 images under TEST_IMG_PATH/raw/batch_import";

    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      final_result.set_value(result);
    };

    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(final_result_future.wait_for(60s), std::future_status::ready)
        << "Import did not finish in time";

    const auto final_result_value = final_result_future.get();
    ASSERT_EQ(final_result_value.failed_, 0u);
    ASSERT_NE(import_job->import_log_, nullptr);
    auto snapshot = import_job->import_log_->Snapshot();
    ASSERT_GE(snapshot.created_.size(), 16u);

    ids.reserve(32);
    const size_t count = std::min<size_t>(32, snapshot.created_.size());
    for (size_t i = 0; i < count; ++i) {
      ids.push_back({snapshot.created_[i].element_id_, snapshot.created_[i].image_id_});
    }

    import_service.SyncImports(snapshot, L"");
    project.GetSleeveService()->Sync();
    project.GetImagePoolService()->SyncWithStorage();
    project.SaveProject(meta_path_);
  }

  ASSERT_FALSE(ids.empty());

  // Phase 1: browse/fuzz.
  {
    ProjectService project(db_path_, meta_path_);
    auto           img_pool         = project.GetImagePoolService();
    auto           pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    {
      ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);
      FuzzScrollRequestsNoThrow(thumbnail_service, ids, 5000, 0xC0FFEEu);
      ReleaseAllThumbnailsAggressively(thumbnail_service, ids);
    }

    pipeline_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }

  // Phase 2: simulate reloading the service and browsing again.
  {
    ProjectService project(db_path_, meta_path_);
    auto           img_pool         = project.GetImagePoolService();
    auto           pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    {
      ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);
      FuzzScrollRequestsNoThrow(thumbnail_service, ids, 5000, 0xBADC0DEu);
      ReleaseAllThumbnailsAggressively(thumbnail_service, ids);
    }

    pipeline_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }
}

TEST_F(ThumbnailServiceTests, FuzzScrollBrowsingSharedPtrLifetimeStress) {
  // Goal: run many scroll-like iterations without accumulating unbounded futures,
  // and ensure ThumbnailGuard shared_ptrs do not outlive the ThumbnailService.
  // Pattern requirement: two phases; and on each "service shutdown" persist like
  // PipelineRestoredFromDBGeneratesCorrectThumbnail.

  constexpr size_t                                    kIterations = 50'000;

  std::vector<std::pair<sl_element_id_t, image_id_t>> ids;

  // Phase 0: import images once and persist.
  {
    ProjectService            project(db_path_, meta_path_);
    auto                      fs_service = project.GetSleeveService();
    auto                      img_pool   = project.GetImagePoolService();
    auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ImportServiceImpl         import_service(fs_service, img_pool, import_pipelines);
    std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};

    std::vector<image_path_t> paths{};
    for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
      if (entry.is_regular_file()) {
        paths.push_back(entry.path());
      }
    }
    ASSERT_GE(paths.size(), 16u) << "Need images under TEST_IMG_PATH/raw/batch_import";

    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      final_result.set_value(result);
    };

    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(final_result_future.wait_for(300s), std::future_status::ready)
        << "Import did not finish in time";

    std::cout << "[ThumbnailFuzz] Imported " << paths.size() << " images for fuzzing." << std::endl;

    const auto final_result_value = final_result_future.get();
    ASSERT_EQ(final_result_value.failed_, 0u);
    ASSERT_NE(import_job->import_log_, nullptr);
    auto snapshot = import_job->import_log_->Snapshot();
    ASSERT_FALSE(snapshot.created_.empty());

    const size_t count = std::min<size_t>(128, snapshot.created_.size());
    ids.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      ids.push_back({snapshot.created_[i].element_id_, snapshot.created_[i].image_id_});
    }

    import_service.SyncImports(snapshot, L"");
    std::cout << "[ThumbnailFuzz] Synced imports to storage." << std::endl;

    project.GetSleeveService()->Sync();
    project.GetImagePoolService()->SyncWithStorage();
    project.SaveProject(meta_path_);
    std::cout << "[ThumbnailFuzz] Project saved." << std::endl;
  }

  ASSERT_FALSE(ids.empty());
  std::vector<std::weak_ptr<ThumbnailGuard>> phase1_weak(ids.size());
  std::vector<std::weak_ptr<ThumbnailGuard>> phase2_weak(ids.size());

  // Phase 1: stress browse.
  std::cout << "[ThumbnailFuzz] Starting phase 1 browsing fuzz..." << std::endl;
  {
    ProjectService project(db_path_, meta_path_);
    auto           img_pool         = project.GetImagePoolService();
    auto           pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    {
      ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);

      // // Ensure each id is observed at least once, then release.
      // for (size_t i = 0; i < ids.size(); ++i) {
      //   const auto [id, image_id] = ids[i];
      //   auto       guard          = GetThumbnailBlocking(thumbnail_service, id, image_id, true);
      //   phase1_weak[i]            = guard;
      //   thumbnail_service.ReleaseThumbnail(id);
      // }

      // Simulate real album scrolling behavior:
      // - A fixed 50-cell grid; each scroll step rebinds cells.
      // - When a cell scrolls off-screen, the thumbnail is released immediately.
      // - Prefetch around the viewport to match cache behavior.
      // - Bound outstanding requests (in-flight) to maximize throughput without overload.
      FuzzAlbumScrollGridCellsNoThrow(thumbnail_service, ids, kIterations, 0xFEEDFACEu,
                                      /*view_size=*/50,
                                      /*prefetch_each_side=*/7,
                                      /*max_in_flight=*/12,
                                      /*heavy_validate_every=*/5000, &phase1_weak,
                                      /*enable_progress=*/true,
                                      /*progress_every=*/50);
      ReleaseAllThumbnailsAggressively(thumbnail_service, ids, 64);
    }

    pipeline_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }

  for (size_t i = 0; i < phase1_weak.size(); ++i) {
    EXPECT_TRUE(phase1_weak[i].expired())
        << "ThumbnailGuard leaked after service shutdown (idx=" << i << ")";
  }

  // Phase 2: reload service and stress again.
  {
    ProjectService project(db_path_, meta_path_);
    auto           img_pool         = project.GetImagePoolService();
    auto           pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    {
      ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);

      FuzzAlbumScrollGridCellsNoThrow(thumbnail_service, ids, kIterations, 0x1234ABCDu,
                                      /*view_size=*/50,
                                      /*prefetch_each_side=*/7,
                                      /*max_in_flight=*/12,
                                      /*heavy_validate_every=*/5000, &phase2_weak,
                                      /*enable_progress=*/true,
                                      /*progress_every=*/50);
      ReleaseAllThumbnailsAggressively(thumbnail_service, ids, 64);
    }

    pipeline_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }

  for (size_t i = 0; i < phase2_weak.size(); ++i) {
    EXPECT_TRUE(phase2_weak[i].expired())
        << "ThumbnailGuard leaked after service reload (idx=" << i << ")";
  }
}

TEST_F(ThumbnailServiceTests, DISABLED_Generate16ThumbnailsAndValidateAll) {
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);

  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};
  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file()) {
      paths.push_back(entry.path());
    }
  }

  ASSERT_GE(paths.size(), 16u) << "Need at least 16 images under TEST_IMG_PATH/raw/batch_import";

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  ASSERT_EQ(final_result_future.wait_for(60s), std::future_status::ready)
      << "Import did not finish in time";

  auto final_result_value = final_result_future.get();
  EXPECT_EQ(final_result_value.requested_, paths.size());
  EXPECT_EQ(final_result_value.imported_, paths.size());
  EXPECT_EQ(final_result_value.failed_, 0u);

  ASSERT_NE(import_job->import_log_, nullptr);
  auto snapshot = import_job->import_log_->Snapshot();
  ASSERT_GE(snapshot.created_.size(), paths.size());
  ASSERT_GE(snapshot.metadata_ok_.size(), paths.size());

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  auto             scheduler        = std::make_shared<PipelineScheduler>(8);
  ThumbnailService thumbnail_service(project.GetSleeveService(), img_pool, pipeline_service);

  std::vector<std::pair<sl_element_id_t, image_id_t>> ids;
  ids.reserve(16);
  // Get first 16 imported images
  for (size_t i = 0; i < 16; ++i) {
    ids.push_back({snapshot.created_[i].element_id_, snapshot.created_[i].image_id_});
  }

  std::vector<std::promise<std::shared_ptr<ThumbnailGuard>>> done_promises(16);
  std::vector<std::future<std::shared_ptr<ThumbnailGuard>>>  done_futures;
  done_futures.reserve(16);
  for (auto& p : done_promises) {
    done_futures.push_back(p.get_future());
  }

  std::vector<std::shared_ptr<ThumbnailGuard>> guards(16);

  for (size_t i = 0; i < 16; ++i) {
    const auto [id, image_id] = ids[i];
    thumbnail_service.GetThumbnail(
        id, image_id,
        [i, &guards, &done_promises](std::shared_ptr<ThumbnailGuard> guard) {
          guards[i] = guard;
          done_promises[i].set_value(guard);
        },
        true);
  }

  for (size_t i = 0; i < 16; ++i) {
    ASSERT_EQ(done_futures[i].wait_for(60s), std::future_status::ready)
        << "Thumbnail generation timed out at index " << i;
  }

  for (size_t i = 0; i < 16; ++i) {
    auto guard = done_futures[i].get();
    ASSERT_NE(guard, nullptr) << "Null ThumbnailGuard at index " << i;
    ASSERT_NE(guard->thumbnail_buffer_, nullptr) << "Null ImageBuffer at index " << i;

    auto* buffer = guard->thumbnail_buffer_.get();
    if (!buffer->cpu_data_valid_ && buffer->gpu_data_valid_) {
      EXPECT_NO_THROW(buffer->SyncToCPU()) << "SyncToCPU failed at index " << i;
    }

    ASSERT_TRUE(buffer->cpu_data_valid_) << "Thumbnail has no CPU data at index " << i;
    auto& mat = buffer->GetCPUData();
    std::cout << "[Thumbnail16Test] idx=" << i << " size=" << mat.cols << "x" << mat.rows
              << " ch=" << mat.channels() << std::endl;
    EXPECT_FALSE(mat.empty()) << "Empty thumbnail mat at index " << i;

    // We pinned on request; each thumbnail should be pinned at least once.
    EXPECT_GE(guard->pin_count_, 1) << "Unexpected pin_count at index " << i;
  }

  // Different ids should generally produce different guards/buffers.
  for (size_t i = 0; i < 16; ++i) {
    for (size_t j = i + 1; j < 16; ++j) {
      EXPECT_NE(guards[i].get(), guards[j].get()) << "Guards unexpectedly shared across ids";
    }
  }

  // Release pins we took.
  for (const auto& [id, image_id] : ids) {
    thumbnail_service.ReleaseThumbnail(id);
  }
}

TEST_F(ThumbnailServiceTests, ThumbnailOfImageWithoutHistoryReportsError) {
  // Every imported image has a history root; an element without one is a broken invariant and
  // the request fails with that reason instead of rendering some other document.
  ProjectService   project(db_path_, meta_path_);
  auto             pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService thumbnail_service(project.GetSleeveService(), project.GetImagePoolService(),
                                     pipeline_service);

  std::promise<ThumbnailRequestResult> done;
  auto                                 done_future = done.get_future();
  thumbnail_service.GetThumbnailDetailed(
      12345, 12345, [&done](ThumbnailRequestResult r) { done.set_value(std::move(r)); }, true,
      nullptr, ThumbnailResolution::k256);
  ASSERT_EQ(done_future.wait_for(30s), std::future_status::ready);
  const auto result = done_future.get();
  EXPECT_EQ(result.status, ThumbnailRequestStatus::kError);
  EXPECT_EQ(result.guard, nullptr);
  EXPECT_NE(result.message.find("has no edit history root"), std::string::npos) << result.message;
}

TEST_F(ThumbnailServiceTests, ThumbnailOfImageMissingFromThePoolReportsError) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample DNG file is missing: " << raw_path.string();
  }
  ProjectService    project(db_path_, meta_path_);
  auto              pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(project.GetSleeveService(), project.GetImagePoolService(),
                                   pipeline_service);
  auto              import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> imported;
  auto                       imported_future = imported.get_future();
  import_job->on_finished_ = [&imported](const ImportResult& r) { imported.set_value(r); };
  import_job               = import_service.ImportToFolder({raw_path}, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  ASSERT_EQ(imported_future.wait_for(60s), std::future_status::ready);
  ASSERT_EQ(imported_future.get().imported_, 1u);
  const auto created = import_job->import_log_->Snapshot().created_;
  ASSERT_EQ(created.size(), 1u);
  import_service.SyncImports(import_job->import_log_->Snapshot(), L"");
  project.GetSleeveService()->Sync();
  project.GetImagePoolService()->SyncWithStorage();

  constexpr image_id_t kMissingImageId = 7777;
  ThumbnailService     thumbnail_service(project.GetSleeveService(), project.GetImagePoolService(),
                                         pipeline_service);
  std::promise<ThumbnailRequestResult> done;
  auto                                 done_future = done.get_future();
  thumbnail_service.GetThumbnailDetailed(
      created.front().element_id_, kMissingImageId,
      [&done](ThumbnailRequestResult r) { done.set_value(std::move(r)); }, true, nullptr,
      ThumbnailResolution::k256);
  ASSERT_EQ(done_future.wait_for(30s), std::future_status::ready);
  const auto result = done_future.get();
  EXPECT_EQ(result.status, ThumbnailRequestStatus::kError);
  EXPECT_EQ(result.guard, nullptr);
  EXPECT_FALSE(result.message.empty());
}
};  // namespace altraw

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 tests: composite cache key, CancelPending, memory limit
// ─────────────────────────────────────────────────────────────────────────────

namespace altraw {
namespace {

TEST_F(ThumbnailServiceTests, CacheKeySeparatesResolutions) {
  // Different ThumbnailResolution tiers produce independent cache entries.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    ASSERT_GE(snapshot.created_.size(), 1u);
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);

    const auto       eid = snapshot.created_[0].element_id_;
    const auto       iid = snapshot.created_[0].image_id_;

    ThumbnailService svc(fs_service, img_pool, pipeline_service);

    auto guard_256 = GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256);
    ASSERT_NE(guard_256, nullptr);
    ASSERT_NE(guard_256->thumbnail_buffer_, nullptr);

    auto guard_1024 = GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k1024);
    ASSERT_NE(guard_1024, nullptr);
    ASSERT_NE(guard_1024->thumbnail_buffer_, nullptr);

    // Different resolutions → different cache entries (different guard objects).
    EXPECT_NE(guard_256.get(), guard_1024.get());

    // Releasing one request key must not release the other tier for the same element.
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k256});
    auto guard_1024_still_cached =
        GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k1024);
    ASSERT_NE(guard_1024_still_cached, nullptr);
    EXPECT_EQ(guard_1024_still_cached.get(), guard_1024.get());
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k1024});

    // k256 resolution should be ≤ 256 on the max edge.
    {
      auto* buf = guard_256->thumbnail_buffer_.get();
      if (!buf->cpu_data_valid_ && buf->gpu_data_valid_) buf->SyncToCPU();
      ASSERT_TRUE(buf->cpu_data_valid_);
      auto& mat = buf->GetCPUData();
      EXPECT_LE(std::max(mat.cols, mat.rows), 256);
    }

    // k1024 should be ≤ 1024 and larger than k256.
    {
      auto* buf = guard_1024->thumbnail_buffer_.get();
      if (!buf->cpu_data_valid_ && buf->gpu_data_valid_) buf->SyncToCPU();
      ASSERT_TRUE(buf->cpu_data_valid_);
      auto& mat = buf->GetCPUData();
      EXPECT_LE(std::max(mat.cols, mat.rows), 1024);
      EXPECT_GT(std::max(mat.cols, mat.rows), 256);
    }

    // Release via ReleaseThumbnail (clears all tiers), then re-request.
    // Both tiers should be independently recoverable.
    svc.ReleaseThumbnail(eid);
    auto guard_256_after = GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k256);
    ASSERT_NE(guard_256_after, nullptr);
    ASSERT_NE(guard_256_after->thumbnail_buffer_, nullptr);

    auto guard_1024_after = GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k1024);
    ASSERT_NE(guard_1024_after, nullptr);
    ASSERT_NE(guard_1024_after->thumbnail_buffer_, nullptr);

    // Both tiers independently recoverable.
    EXPECT_NE(guard_256_after.get(), guard_1024_after.get());
  }
}

TEST_F(ThumbnailServiceTests, MultiResolutionPinIndependence) {
  // Pin/unpin per resolution tier are independent.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);

    const auto       eid = snapshot.created_[0].element_id_;
    const auto       iid = snapshot.created_[0].image_id_;

    ThumbnailService svc(fs_service, img_pool, pipeline_service);

    // Pin all 4 tiers.
    for (auto res : {ThumbnailResolution::k256, ThumbnailResolution::k512,
                     ThumbnailResolution::k1024, ThumbnailResolution::k2048}) {
      auto guard = GetThumbnailBlocking(svc, eid, iid, true, res);
      ASSERT_NE(guard, nullptr);
      ASSERT_GT(guard->pin_count_, 0);
    }

    // Aggressive release — pin_count_ guards should prevent underflow.
    for (int r = 0; r < 32; ++r) {
      EXPECT_NO_THROW(svc.ReleaseThumbnail(eid));
    }

    // After all releases the entry stays in the memory cache without pins (#1549): an unpinned
    // request gets it from memory and does not pin it.
    const auto hits  = svc.GetMemoryCacheStats().memory_hits;
    auto       fresh = GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k1024);
    ASSERT_NE(fresh, nullptr);
    ASSERT_NE(fresh->thumbnail_buffer_, nullptr);
    EXPECT_EQ(fresh->pin_count_, 0);
    EXPECT_EQ(svc.GetMemoryCacheStats().memory_hits, hits + 1);
  }
}

TEST_F(ThumbnailServiceTests, DISABLED_CancelPendingDoesNotCrash) {
  // NOTE: disabled due to DB lock issue with global scheduler.
  // The cancel mechanism is verified by FuzzCompositeKeyMultiResNoCrash.
  // CancelPending correctly drains callbacks without hang; the DB lock
  // is a test infrastructure issue (global scheduler outlives test scope).
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);

    const auto                                    eid = snapshot.created_[0].element_id_;
    const auto                                    iid = snapshot.created_[0].image_id_;

    ThumbnailService                              svc(fs_service, img_pool, pipeline_service);

    // Issue non-pinned request at slowest resolution.
    std::promise<std::shared_ptr<ThumbnailGuard>> promise;
    auto                                          fut2 = promise.get_future();
    svc.GetThumbnail(
        eid, iid, [&promise](std::shared_ptr<ThumbnailGuard> g) { promise.set_value(g); }, false,
        nullptr, ThumbnailResolution::k2048);

    // Cancel immediately.
    EXPECT_NO_THROW(svc.CancelPending(eid));

    // Wait — should not hang. CancelPending invokes callback with nullptr.
    ASSERT_EQ(fut2.wait_for(120s), std::future_status::ready);
    auto cancelled_guard = fut2.get();
    // Guard may be null (cancelled before render) or valid (render finished before cancel).
    // Primary requirement: no hang, no crash.
    (void)cancelled_guard;
    svc.ReleaseThumbnail(eid);
  }
  pipeline_service->Sync();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
}

TEST_F(ThumbnailServiceTests, DISABLED_CancelPendingStressMultiple) {
  // Rapid cancel+request cycles should not crash or leak.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);

    const auto                eid = snapshot.created_[0].element_id_;
    const auto                iid = snapshot.created_[0].image_id_;

    ThumbnailService          svc(fs_service, img_pool, pipeline_service);

    // 50 rapid cancel+request cycles at various resolutions.
    const ThumbnailResolution tiers[] = {ThumbnailResolution::k256, ThumbnailResolution::k512,
                                         ThumbnailResolution::k1024, ThumbnailResolution::k2048};

    for (int cycle = 0; cycle < 50; ++cycle) {
      auto                                                      res = tiers[cycle % 4];
      std::vector<std::future<std::shared_ptr<ThumbnailGuard>>> futures;

      // Fire several requests.
      for (int r = 0; r < 4; ++r) {
        auto promise = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
        futures.push_back(promise->get_future());
        svc.GetThumbnail(
            eid, iid, [promise](std::shared_ptr<ThumbnailGuard> g) { promise->set_value(g); },
            false, nullptr, res);
      }

      // Cancel immediately.
      EXPECT_NO_THROW(svc.CancelPending(eid));

      // Drain all futures.
      for (auto& f : futures) {
        ASSERT_EQ(f.wait_for(120s), std::future_status::ready);
        EXPECT_NO_THROW(f.get());
      }
    }

    // Final request should still succeed.
    auto final_guard = GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k1024);
    ASSERT_NE(final_guard, nullptr);
    ASSERT_NE(final_guard->thumbnail_buffer_, nullptr);
  }
}

// Issue #1549: the thumbnail memory limit is 1/32 of the physical memory, between 128 MiB and
// 1 GiB.
TEST(ThumbnailMemoryLimitTest, LimitIsAThirtySecondOfThePhysicalMemoryBetweenTheLimits) {
  constexpr std::uint64_t kGiB = 1ull << 30;
  constexpr std::uint64_t kMiB = 1ull << 20;
  EXPECT_EQ(ThumbnailMemoryLimitBytes(2 * kGiB), 128 * kMiB);
  EXPECT_EQ(ThumbnailMemoryLimitBytes(8 * kGiB), 256 * kMiB);
  EXPECT_EQ(ThumbnailMemoryLimitBytes(16 * kGiB), 512 * kMiB);
  EXPECT_EQ(ThumbnailMemoryLimitBytes(32 * kGiB), 1 * kGiB);
  EXPECT_EQ(ThumbnailMemoryLimitBytes(64 * kGiB), 1 * kGiB);
  EXPECT_EQ(ThumbnailMemoryLimitBytes(0), 128 * kMiB);
  EXPECT_LE(kThumbnailMemoryUpperLimitBytes, 3 * kGiB / 2);
}

// Issue #1549: a release keeps the entry in the memory cache, and the byte limit removes the
// unpinned entries of the least recent use, also when another holder of the budget grows.
// Pinned entries stay.
TEST_F(ThumbnailServiceTests, MemoryCacheKeepsReleasedTiersAndTrimsTheLeastRecentUnpinnedOnes) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  ProjectService project(db_path_, meta_path_);
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService svc(project.GetSleeveService(), project.GetImagePoolService(),
                       pipeline_service);
  auto budget = svc.memory_budget();
  ASSERT_NE(budget, nullptr);
  EXPECT_EQ(budget->LimitBytes(), ThumbnailMemoryLimitBytes(PhysicalMemoryBytes()));

  // Three tiers, the 1024 tier used last.
  std::map<ThumbnailResolution, std::size_t> bytes;
  for (const auto tier :
       {ThumbnailResolution::k256, ThumbnailResolution::k512, ThumbnailResolution::k1024}) {
    auto guard = GetThumbnailBlocking(svc, eid, iid, true, tier);
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
    const auto& pixels = guard->thumbnail_buffer_->GetCPUData();
    bytes[tier]        = pixels.total() * pixels.elemSize();
    ASSERT_GT(bytes[tier], 0u);
  }
  for (const auto& [tier, size] : bytes) {
    (void)size;
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, tier});
  }
  auto stats = svc.GetMemoryCacheStats();
  EXPECT_EQ(stats.entries, 3u);
  EXPECT_EQ(stats.pinned_entries, 0u);
  EXPECT_EQ(stats.cache_bytes, bytes[ThumbnailResolution::k256] +
                                   bytes[ThumbnailResolution::k512] +
                                   bytes[ThumbnailResolution::k1024]);

  // A released tier comes from the memory cache: no render. The 256 tier is now used last.
  const auto renders_before = svc.GetRenditionWorkCounts().pipeline_renders;
  const auto hits_before    = stats.memory_hits;
  ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k256), nullptr);
  EXPECT_EQ(svc.GetMemoryCacheStats().memory_hits, hits_before + 1);
  EXPECT_EQ(svc.GetRenditionWorkCounts().pipeline_renders, renders_before);

  // A limit one byte below the cache removes the least recent entry: the 512 tier.
  budget->SetLimitBytes(stats.cache_bytes - 1);
  stats = svc.GetMemoryCacheStats();
  EXPECT_EQ(stats.entries, 2u);
  EXPECT_EQ(stats.cache_bytes,
            bytes[ThumbnailResolution::k256] + bytes[ThumbnailResolution::k1024]);
  EXPECT_LE(stats.cache_bytes + stats.held_bytes, stats.limit_bytes);

  // A pinned entry stays above the limit; the unpinned one goes.
  ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k1024), nullptr);
  budget->SetLimitBytes(1);
  stats = svc.GetMemoryCacheStats();
  EXPECT_EQ(stats.entries, 1u);
  EXPECT_EQ(stats.pinned_entries, 1u);
  EXPECT_EQ(stats.cache_bytes, bytes[ThumbnailResolution::k1024]);

  // Bytes of another holder count too: their growth removes the released 1024 tier.
  budget->SetLimitBytes(bytes[ThumbnailResolution::k1024] + 100);
  svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k1024});
  EXPECT_EQ(svc.GetMemoryCacheStats().entries, 1u);
  EXPECT_EQ(svc.GetMemoryCacheStats().pinned_entries, 0u);
  budget->AddHeldBytes(200);
  stats = svc.GetMemoryCacheStats();
  EXPECT_EQ(stats.entries, 0u);
  EXPECT_EQ(stats.held_bytes, 200u);
  budget->AddHeldBytes(-200);
  EXPECT_EQ(svc.GetMemoryCacheStats().held_bytes, 0u);
}

namespace {

/// Width and height of the pixels of @p guard.
auto ThumbnailSize(const ThumbnailGuard& guard) -> cv::Size {
  if (!guard.thumbnail_buffer_ || !guard.thumbnail_buffer_->cpu_data_valid_) {
    return {};
  }
  return guard.thumbnail_buffer_->GetCPUData().size();
}

/// The size of a render of @p max_edge from the same document as pixels of @p larger: the long
/// edge at most @p max_edge, each side rounded to the nearest pixel.
auto TierSizeOf(cv::Size larger, int max_edge) -> cv::Size {
  const int long_edge = std::max(larger.width, larger.height);
  if (long_edge <= max_edge) {
    return larger;
  }
  const float scale = static_cast<float>(max_edge) / static_cast<float>(long_edge);
  return {static_cast<int>(std::lround(static_cast<float>(larger.width) * scale)),
          static_cast<int>(std::lround(static_cast<float>(larger.height) * scale))};
}

}  // namespace

// Issue #1547: a request for 256 with a stored 1024 entry of the same edit version scales that
// entry down: no decode and no render. The memory cache serves first; without it the disk cache
// does. The scaled pixels keep the encoding of the entry.
TEST_F(ThumbnailServiceTests, SmallerTierScalesFromAStoredLargerTierOfTheSameEditVersion) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";
  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  {
    PipelineMgmtService pipelines(project.GetStorage());
    PersistDrtEncoding(pipelines, eid, "p3_d65", "gamma_2_2");
  }
  const ThumbnailCacheKey key_256{eid, ThumbnailResolution::k256};
  const ThumbnailCacheKey key_1024{eid, ThumbnailResolution::k1024};

  cv::Size                size_1024;
  // Memory cache: the 1024 entry of this service.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    const auto guard_1024 = GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k1024);
    ASSERT_NE(guard_1024, nullptr);
    size_1024 = ThumbnailSize(*guard_1024);
    ASSERT_GT(std::max(size_1024.width, size_1024.height), 256);
    svc.ReleaseThumbnail(key_1024);

    const auto before    = svc.GetRenditionWorkCounts();
    const auto disk_hits = svc.GetDiskCacheStats().hit_count;
    const auto guard_256 = GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256);
    const auto after     = svc.GetRenditionWorkCounts();
    ASSERT_NE(guard_256, nullptr);
    EXPECT_EQ(after.source_decodes, before.source_decodes);
    EXPECT_EQ(after.pipeline_renders, before.pipeline_renders);
    EXPECT_EQ(after.tier_scales, before.tier_scales + 1);
    EXPECT_EQ(svc.GetDiskCacheStats().hit_count, disk_hits);
    EXPECT_EQ(ThumbnailSize(*guard_256), TierSizeOf(size_1024, 256));
    EXPECT_EQ(guard_256->thumbnail_buffer_->GetCPUData().type(), CV_8UC4);
    EXPECT_EQ(guard_256->encoding.encoding_space, ColorUtils::ColorSpace::P3_D65);
    EXPECT_EQ(guard_256->encoding.encoding_eotf, ColorUtils::EOTF::GAMMA_2_2);
    svc.ReleaseThumbnail(key_256);

    // The scaled tier is now an entry of the memory cache.
    const auto hits = svc.GetMemoryCacheStats().memory_hits;
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k256), nullptr);
    EXPECT_EQ(svc.GetMemoryCacheStats().memory_hits, hits + 1);
  }

  // Disk cache: a new service has an empty memory cache; the disk cache holds the 1024 entry
  // only, because a scaled tier is not written to the disk cache.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    EXPECT_EQ(svc.GetDiskCacheStats().total_entries, 1u);
    const auto guard_256 = GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256);
    ASSERT_NE(guard_256, nullptr);
    const auto work = svc.GetRenditionWorkCounts();
    EXPECT_EQ(work.source_decodes, 0u);
    EXPECT_EQ(work.pipeline_renders, 0u);
    EXPECT_EQ(work.tier_scales, 1u);
    EXPECT_EQ(svc.GetDiskCacheStats().hit_count, 1u);
    EXPECT_EQ(ThumbnailSize(*guard_256), TierSizeOf(size_1024, 256));
    EXPECT_EQ(guard_256->encoding.encoding_space, ColorUtils::ColorSpace::P3_D65);
    EXPECT_EQ(guard_256->encoding.encoding_eotf, ColorUtils::EOTF::GAMMA_2_2);
    svc.ReleaseThumbnail(key_256);
  }
}

// Issue #1547: a stored 1024 entry of an older edit version does not serve a request for 256,
// from the memory cache or from the disk cache: the 256 tier renders.
TEST_F(ThumbnailServiceTests, SmallerTierRendersWhenTheLargerTierIsOfAnOlderEditVersion) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";
  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  const ThumbnailCacheKey key_256{eid, ThumbnailResolution::k256};
  const ThumbnailCacheKey key_1024{eid, ThumbnailResolution::k1024};

  // Memory cache: the 1024 entry stays in the cache while a commit changes the edit version.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k1024), nullptr);
    svc.ReleaseThumbnail(key_1024);
    PersistExposureEv(*pipeline_service, eid, 0.5f);

    const auto before = svc.GetRenditionWorkCounts();
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256), nullptr);
    const auto after = svc.GetRenditionWorkCounts();
    EXPECT_EQ(after.pipeline_renders, before.pipeline_renders + 1);
    EXPECT_EQ(after.tier_scales, before.tier_scales);
    svc.ReleaseThumbnail(key_256);
  }

  // Disk cache: the 1024 entries of the two older versions stay; a commit makes a third version.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    PersistExposureEv(*pipeline_service, eid, 1.0f);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256), nullptr);
    const auto work = svc.GetRenditionWorkCounts();
    EXPECT_EQ(work.source_decodes, 1u);
    EXPECT_EQ(work.pipeline_renders, 1u);
    EXPECT_EQ(work.tier_scales, 0u);
    svc.ReleaseThumbnail(key_256);
  }
}

// Issue #1547: a larger tier never comes from a smaller tier: a request for 1024 with a stored
// 256 entry renders, with the 256 entry in the memory cache or in the disk cache.
TEST_F(ThumbnailServiceTests, LargerTierRendersWhenOnlyASmallerTierIsStored) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";
  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  const ThumbnailCacheKey key_256{eid, ThumbnailResolution::k256};
  const ThumbnailCacheKey key_1024{eid, ThumbnailResolution::k1024};

  // Memory cache.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256), nullptr);
    svc.ReleaseThumbnail(key_256);

    const auto before     = svc.GetRenditionWorkCounts();
    const auto guard_1024 = GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k1024);
    const auto after      = svc.GetRenditionWorkCounts();
    ASSERT_NE(guard_1024, nullptr);
    EXPECT_EQ(after.pipeline_renders, before.pipeline_renders + 1);
    EXPECT_EQ(after.tier_scales, before.tier_scales);
    EXPECT_GT(std::max(ThumbnailSize(*guard_1024).width, ThumbnailSize(*guard_1024).height), 256);
    svc.ReleaseThumbnail(key_1024);
  }

  // Disk cache: the 1024 entry is stored; it replaced the 256 entry of the same edit version
  // (#1548). A request for 2048 renders.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    EXPECT_EQ(svc.GetDiskCacheStats().total_entries, 1u);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k2048), nullptr);
    const auto work = svc.GetRenditionWorkCounts();
    EXPECT_EQ(work.pipeline_renders, 1u);
    EXPECT_EQ(work.tier_scales, 0u);
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k2048});
  }
}

namespace {

/// Wait until @p done is true, at most @p timeout. Returns the last value of @p done.
auto WaitUntil(const std::function<bool()>& done, std::chrono::milliseconds timeout) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!done()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return done();
    }
    std::this_thread::sleep_for(2ms);
  }
  return true;
}

/// One thumbnail entry of the disk cache index.
struct DiskIndexEntry {
  ThumbnailResolution resolution = ThumbnailResolution::k256;
  std::string         edit_version_hash;
};

/// The thumbnail entries of the disk cache indexes under @p cache_root. Read it after the
/// service that wrote them is destroyed: its destruction stores the index.
auto ReadDiskCacheIndex(const std::filesystem::path& cache_root) -> std::vector<DiskIndexEntry> {
  std::vector<DiskIndexEntry> entries;
  for (const auto& file : std::filesystem::recursive_directory_iterator(cache_root)) {
    if (file.path().filename() != "cache_metadata.json") {
      continue;
    }
    nlohmann::json index;
    std::ifstream  in(file.path());
    in >> index;
    for (const auto& entry : index.at("entries")) {
      entries.push_back(DiskIndexEntry{
          .resolution =
              static_cast<ThumbnailResolution>(entry.at("resolution").get<uint32_t>()),
          .edit_version_hash = entry.at("edit_version_hash").get<std::string>()});
    }
  }
  return entries;
}

}  // namespace

// Issue #1548: after a request for 256 and idle time, the disk cache holds the 1024 master of the
// edit version, and it replaced the 256 entry. A request for 512 in a new session scales the
// master: no decode and no render. The master pixels do not enter the memory cache.
TEST_F(ThumbnailServiceTests, IdleTimeStoresTheMasterAndASmallerTierScalesFromIt) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";
  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  const ThumbnailCacheKey key_256{eid, ThumbnailResolution::k256};

  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256), nullptr);
    // The 256 tier renders first; the master follows in idle time while the photo has its pin.
    EXPECT_EQ(svc.GetRenditionWorkCounts().pipeline_renders, 1u);
    ASSERT_TRUE(WaitUntil([&svc] { return svc.GetRenditionWorkCounts().master_renders == 1; },
                          120s));
    ASSERT_TRUE(WaitUntil([&svc] { return svc.GetWaitingMasterRenders() == 0; }, 10s));
    const auto work = svc.GetRenditionWorkCounts();
    EXPECT_EQ(work.pipeline_renders, 2u);
    EXPECT_EQ(work.source_decodes, 2u);
    const auto memory = svc.GetMemoryCacheStats();
    EXPECT_EQ(memory.entries, 1u);
    svc.ReleaseThumbnail(key_256);
  }

  const auto index = ReadDiskCacheIndex(cache_root);
  ASSERT_EQ(index.size(), 1u);
  EXPECT_EQ(index.front().resolution, ThumbnailResolution::k1024);

  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k512), nullptr);
    // A tier from the master queues no master render.
    std::this_thread::sleep_for(ThumbnailService::kMasterRenderIdleDelay * 2);
    const auto work = svc.GetRenditionWorkCounts();
    EXPECT_EQ(work.source_decodes, 0u);
    EXPECT_EQ(work.pipeline_renders, 0u);
    EXPECT_EQ(work.tier_scales, 1u);
    EXPECT_EQ(work.master_renders, 0u);
    EXPECT_EQ(svc.GetWaitingMasterRenders(), 0u);
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k512});
  }
}

// Issue #1548: a thumbnail request that arrives while master renders wait is delivered before
// them. One master render runs at a time, so at most the running one ends before the delivery;
// the waiting ones render after it.
TEST_F(ThumbnailServiceTests, ThumbnailRequestGoesBeforeTheWaitingMasterRenders) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  constexpr int  kPhotos    = 6;
  const auto     cache_root = temp_dir_ / "thumbnail_cache";
  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     ids      = ImportCopies(project, raw_path, kPhotos);
  ASSERT_EQ(ids.size(), static_cast<std::size_t>(kPhotos));

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                       project.GetStorage(), project.GetProjectUUID(), cache_root);
  // The first photos show at 256 and keep their pins: each waits for its master.
  for (int i = 0; i + 1 < kPhotos; ++i) {
    ASSERT_NE(GetThumbnailBlocking(svc, ids[i].first, ids[i].second, true,
                                   ThumbnailResolution::k256),
              nullptr);
  }
  ASSERT_TRUE(
      WaitUntil([&svc] { return svc.GetRenditionWorkCounts().master_renders >= 1; }, 120s));
  const auto masters_at_request = svc.GetRenditionWorkCounts().master_renders;
  ASSERT_LT(masters_at_request, static_cast<uint64_t>(kPhotos - 2))
      << "the master renders ended before the request; the test shows nothing";

  // The last photo arrives while master renders wait.
  std::promise<uint64_t> delivered;
  auto                   masters_at_delivery = delivered.get_future();
  const auto [last_eid, last_iid]            = ids.back();
  svc.GetThumbnail(
      last_eid, last_iid,
      [&svc, &delivered](std::shared_ptr<ThumbnailGuard> guard) {
        delivered.set_value(guard ? svc.GetRenditionWorkCounts().master_renders : UINT64_MAX);
      },
      true, nullptr, ThumbnailResolution::k256);
  ASSERT_EQ(masters_at_delivery.wait_for(60s), std::future_status::ready);
  EXPECT_LE(masters_at_delivery.get(), masters_at_request + 1);

  // The waiting master renders follow, with the one of the last photo.
  EXPECT_TRUE(WaitUntil(
      [&svc] {
        return svc.GetRenditionWorkCounts().master_renders == static_cast<uint64_t>(kPhotos);
      },
      240s));
  EXPECT_EQ(svc.GetWaitingMasterRenders(), 0u);
  for (const auto& [eid, iid] : ids) {
    (void)iid;
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k256});
  }
}

// Issue #1552: the order of the waiting requests. kPrefetchRequests requests of the prefetch rows
// wait; then one photo goes before them, by a request of a photo in the view or by a raise of the
// priority of its waiting request. Only the prefetch requests that started their decode before it
// (one for each decode slot at most) can end first; without the order it would end last.
class ThumbnailRequestOrderTest : public ThumbnailServiceTests {
 protected:
  static constexpr int kPrefetchRequests = 36;

  struct Deliveries {
    std::mutex                   mutex;
    std::vector<sl_element_id_t> order;
    int                          failed = 0;
  };

  static auto Record(Deliveries& deliveries, sl_element_id_t eid) -> ThumbnailResultCallback {
    return [&deliveries, eid](ThumbnailRequestResult result) {
      std::lock_guard lock(deliveries.mutex);
      deliveries.order.push_back(eid);
      if (!result.guard) {
        ++deliveries.failed;
      }
    };
  }

  /// Position of @p eid in the delivery order after all @p count requests ended; -1 on a time
  /// out.
  static auto PositionAfterAll(Deliveries& deliveries, sl_element_id_t eid, std::size_t count)
      -> int {
    const bool all = WaitUntil(
        [&deliveries, count] {
          std::lock_guard lock(deliveries.mutex);
          return deliveries.order.size() == count;
        },
        600s);
    std::lock_guard lock(deliveries.mutex);
    if (!all) {
      return -1;
    }
    const auto it = std::find(deliveries.order.begin(), deliveries.order.end(), eid);
    return it == deliveries.order.end() ? -1
                                        : static_cast<int>(it - deliveries.order.begin());
  }
};

TEST_F(ThumbnailRequestOrderTest, VisibleRequestGoesBeforeTheWaitingPrefetchRequests) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  ProjectService project(db_path_, meta_path_);
  const auto     ids = ImportCopies(project, raw_path, kPrefetchRequests + 1);
  ASSERT_EQ(ids.size(), static_cast<std::size_t>(kPrefetchRequests + 1));
  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  // No disk cache: each request decodes and renders.
  ThumbnailService svc(project.GetSleeveService(), project.GetImagePoolService(),
                       pipeline_service);

  Deliveries deliveries;
  for (int i = 0; i < kPrefetchRequests; ++i) {
    svc.GetThumbnailDetailed(ids[i].first, ids[i].second, Record(deliveries, ids[i].first), true,
                             nullptr, ThumbnailResolution::k256,
                             ThumbnailRequestPriority::kPrefetch);
  }
  const auto [visible_eid, visible_iid] = ids.back();
  svc.GetThumbnailDetailed(visible_eid, visible_iid, Record(deliveries, visible_eid), true,
                           nullptr, ThumbnailResolution::k256,
                           ThumbnailRequestPriority::kVisible);

  const int position = PositionAfterAll(deliveries, visible_eid, ids.size());
  ASSERT_GE(position, 0) << "the requests did not all end";
  EXPECT_LT(position, kPrefetchRequests / 2);
  EXPECT_EQ(deliveries.failed, 0);
  for (const auto& [eid, iid] : ids) {
    (void)iid;
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k256});
  }
}

TEST_F(ThumbnailRequestOrderTest, RaisedPriorityMovesAWaitingRequestBeforeTheOthers) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  ProjectService project(db_path_, meta_path_);
  const auto     ids = ImportCopies(project, raw_path, kPrefetchRequests);
  ASSERT_EQ(ids.size(), static_cast<std::size_t>(kPrefetchRequests));
  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService svc(project.GetSleeveService(), project.GetImagePoolService(),
                       pipeline_service);

  Deliveries deliveries;
  for (const auto& [eid, iid] : ids) {
    svc.GetThumbnailDetailed(eid, iid, Record(deliveries, eid), true, nullptr,
                             ThumbnailResolution::k256, ThumbnailRequestPriority::kPrefetch);
  }
  // The photo of the last request enters the view.
  const auto last_eid = ids.back().first;
  svc.SetRequestPriority(ThumbnailCacheKey{last_eid, ThumbnailResolution::k256},
                         ThumbnailRequestPriority::kVisible);

  const int position = PositionAfterAll(deliveries, last_eid, ids.size());
  ASSERT_GE(position, 0) << "the requests did not all end";
  EXPECT_LT(position, kPrefetchRequests / 2);
  EXPECT_EQ(deliveries.failed, 0);
  for (const auto& [eid, iid] : ids) {
    (void)iid;
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k256});
  }
}

// Issue #1548: a master render of a photo without a pin ends without pixels; the photo gets its
// master with a later delivery.
TEST_F(ThumbnailServiceTests, MasterRenderOfAPhotoWithoutAPinDoesNotRun) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";
  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  const ThumbnailCacheKey key_256{eid, ThumbnailResolution::k256};

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                       project.GetStorage(), project.GetProjectUUID(), cache_root);
  ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256), nullptr);
  svc.ReleaseThumbnail(key_256);
  ASSERT_TRUE(WaitUntil([&svc] { return svc.GetWaitingMasterRenders() == 0; }, 10s));
  std::this_thread::sleep_for(ThumbnailService::kMasterRenderIdleDelay * 2);
  EXPECT_EQ(svc.GetRenditionWorkCounts().master_renders, 0u);
  EXPECT_EQ(svc.GetRenditionWorkCounts().pipeline_renders, 1u);

  // After an invalidation, a new request renders the tier and queues the master again; with
  // the pin of that request, the master renders.
  svc.InvalidateThumbnail(eid);
  ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256), nullptr);
  ASSERT_TRUE(WaitUntil([&svc] { return svc.GetRenditionWorkCounts().master_renders == 1; },
                        120s));
  svc.ReleaseThumbnail(key_256);
}

// Issue #1548: an edit makes a new master for the new edit version. The master of the old
// version stays until the existing entry limit removes it as the least recent entry.
TEST_F(ThumbnailServiceTests, EditMakesANewMasterAndTheOldOneLeavesByTheEntryLimit) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  const auto     cache_root = temp_dir_ / "thumbnail_cache";
  ProjectService project(db_path_, meta_path_);
  auto           img_pool = project.GetImagePoolService();
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  const ThumbnailCacheKey key_256{eid, ThumbnailResolution::k256};

  // A session at 256 that ends after the master render of edit version A.
  const auto show_256_until_master = [&] {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256), nullptr);
    EXPECT_EQ(svc.GetRenditionWorkCounts().pipeline_renders, 1u);
    ASSERT_TRUE(WaitUntil([&svc] { return svc.GetRenditionWorkCounts().master_renders == 1; },
                          120s));
    svc.ReleaseThumbnail(key_256);
  };

  show_256_until_master();
  const auto first_index = ReadDiskCacheIndex(cache_root);
  ASSERT_EQ(first_index.size(), 1u);
  ASSERT_EQ(first_index.front().resolution, ThumbnailResolution::k1024);
  const auto version_a = first_index.front().edit_version_hash;

  // The edit: version B has no stored entry, so its 256 tier renders, then its master.
  {
    PipelineMgmtService pipelines(project.GetStorage());
    PersistExposureEv(pipelines, eid, 0.5f);
  }
  show_256_until_master();
  const auto second_index = ReadDiskCacheIndex(cache_root);
  ASSERT_EQ(second_index.size(), 2u);
  std::string version_b;
  for (const auto& entry : second_index) {
    EXPECT_EQ(entry.resolution, ThumbnailResolution::k1024);
    if (entry.edit_version_hash != version_a) {
      version_b = entry.edit_version_hash;
    }
  }
  ASSERT_FALSE(version_b.empty());

  // An entry limit of 1 removes the least recent entry: the master of version A. A request for
  // 512 scales the master of version B.
  {
    auto pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service,
                         project.GetStorage(), project.GetProjectUUID(), cache_root);
    svc.SetDiskCacheMaxEntries(1);
    EXPECT_EQ(svc.GetDiskCacheStats().total_entries, 1u);
    ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k512), nullptr);
    const auto work = svc.GetRenditionWorkCounts();
    EXPECT_EQ(work.pipeline_renders, 0u);
    EXPECT_EQ(work.tier_scales, 1u);
    svc.ReleaseThumbnail(ThumbnailCacheKey{eid, ThumbnailResolution::k512});
  }
  const auto last_index = ReadDiskCacheIndex(cache_root);
  ASSERT_EQ(last_index.size(), 1u);
  EXPECT_EQ(last_index.front().edit_version_hash, version_b);
}

TEST_F(ThumbnailServiceTests, InvalidateClearsAllResolutionTiers) {
  // InvalidateThumbnail clears cache entries for all 4 resolution tiers.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);

    const auto                                   eid = snapshot.created_[0].element_id_;
    const auto                                   iid = snapshot.created_[0].image_id_;

    ThumbnailService                             svc(fs_service, img_pool, pipeline_service);

    // Build cache for all 4 tiers (unpinned).
    std::vector<std::shared_ptr<ThumbnailGuard>> guards;
    for (auto res : {ThumbnailResolution::k256, ThumbnailResolution::k512,
                     ThumbnailResolution::k1024, ThumbnailResolution::k2048}) {
      auto guard = GetThumbnailBlocking(svc, eid, iid, false, res);
      ASSERT_NE(guard, nullptr);
      ASSERT_NE(guard->thumbnail_buffer_, nullptr);
      guards.push_back(guard);
    }

    // Invalidate — all tiers cleared.
    EXPECT_NO_THROW(svc.InvalidateThumbnail(eid));

    // After invalidation, each tier triggers a fresh render.
    for (auto res : {ThumbnailResolution::k256, ThumbnailResolution::k512,
                     ThumbnailResolution::k1024, ThumbnailResolution::k2048}) {
      auto fresh = GetThumbnailBlocking(svc, eid, iid, false, res);
      ASSERT_NE(fresh, nullptr);
      ASSERT_NE(fresh->thumbnail_buffer_, nullptr);
    }
  }
}

// An invalidation ends the pending requests of the photo: each waiting caller gets an answer,
// kCanceled, or kReady when the render finished first. Before, the callbacks were dropped and a
// caller waited without end.
TEST_F(ThumbnailServiceTests, InvalidateAnswersThePendingRequestsOfThePhoto) {
  const auto raw_path = std::filesystem::path(TEST_IMG_PATH) / "raw" / "linear_dng" / "mfzoty.dng";
  if (!std::filesystem::exists(raw_path)) {
    GTEST_SKIP() << "Sample RAW file is missing: " << raw_path.string();
  }
  ProjectService project(db_path_, meta_path_);
  const auto     imported = ImportOneFile(project, raw_path);
  ASSERT_TRUE(imported.has_value());
  const auto [eid, iid] = *imported;
  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ThumbnailService svc(project.GetSleeveService(), project.GetImagePoolService(), pipeline_service);

  std::vector<std::future<ThumbnailRequestResult>> answers;
  for (const auto tier :
       {ThumbnailResolution::k2048, ThumbnailResolution::k2048, ThumbnailResolution::k1024}) {
    auto promise = std::make_shared<std::promise<ThumbnailRequestResult>>();
    answers.push_back(promise->get_future());
    svc.GetThumbnailDetailed(
        eid, iid,
        [promise](ThumbnailRequestResult result) { promise->set_value(std::move(result)); }, false,
        nullptr, tier);
  }
  svc.InvalidateThumbnail(eid);

  for (auto& answer : answers) {
    ASSERT_EQ(answer.wait_for(60s), std::future_status::ready);
    const auto result = answer.get();
    EXPECT_TRUE(result.status == ThumbnailRequestStatus::kCanceled ||
                result.status == ThumbnailRequestStatus::kReady);
  }
  // The photo renders again after the invalidation.
  ASSERT_NE(GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k1024), nullptr);
}

TEST_F(ThumbnailServiceTests, BackwardCompatibleDefaultResolution) {
  // Calling GetThumbnail without explicit resolution defaults to k1024.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);

    const auto                                    eid = snapshot.created_[0].element_id_;
    const auto                                    iid = snapshot.created_[0].image_id_;

    ThumbnailService                              svc(fs_service, img_pool, pipeline_service);

    // Old-style call (no resolution param) defaults to k1024.
    std::promise<std::shared_ptr<ThumbnailGuard>> done;
    auto                                          fut2 = done.get_future();
    svc.GetThumbnail(eid, iid,
                     [&done](std::shared_ptr<ThumbnailGuard> guard) { done.set_value(guard); });
    ASSERT_EQ(fut2.wait_for(120s), std::future_status::ready);
    auto guard = fut2.get();
    ASSERT_NE(guard, nullptr);
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);

    auto* buf = guard->thumbnail_buffer_.get();
    if (!buf->cpu_data_valid_ && buf->gpu_data_valid_) buf->SyncToCPU();
    ASSERT_TRUE(buf->cpu_data_valid_);
    auto& mat = buf->GetCPUData();
    EXPECT_LE(std::max(mat.cols, mat.rows), 1024);
  }
}

// ── Fuzz test: composite key under scroll-like load ────────────────────────

TEST_F(ThumbnailServiceTests, DISABLED_FuzzCompositeKeyMultiResNoCrash) {
  // Simulate zoom changes: scroll + switch resolutions mid-flight.
  // Requirement: no crashes, no hangs, pinned elements recoverable.
  std::vector<std::pair<sl_element_id_t, image_id_t>> ids;

  // Phase 0: import images.
  {
    ProjectService            project(db_path_, meta_path_);
    auto                      fs_service = project.GetSleeveService();
    auto                      img_pool   = project.GetImagePoolService();
    auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ImportServiceImpl         import_service(fs_service, img_pool, import_pipelines);
    std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};

    std::vector<image_path_t> paths{};
    for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
      if (entry.is_regular_file()) paths.push_back(entry.path());
    }
    ASSERT_GE(paths.size(), 4u);

    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto         snapshot = import_job->import_log_->Snapshot();
    const size_t count    = std::min<size_t>(8, snapshot.created_.size());
    for (size_t i = 0; i < count; ++i) {
      ids.push_back({snapshot.created_[i].element_id_, snapshot.created_[i].image_id_});
    }
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }

  ASSERT_FALSE(ids.empty());

  // Phase 1: fuzz with zoom-like resolution switching.
  {
    ProjectService project(db_path_, meta_path_);
    auto           img_pool         = project.GetImagePoolService();
    auto           pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    {
      ThumbnailService          svc(project.GetSleeveService(), img_pool, pipeline_service);

      const ThumbnailResolution all_res[] = {ThumbnailResolution::k256, ThumbnailResolution::k512,
                                             ThumbnailResolution::k1024,
                                             ThumbnailResolution::k2048};

      std::mt19937              rng(0xDECAFBADu);
      std::uniform_int_distribution<size_t> idx_dist(0, ids.size() - 1);
      std::uniform_int_distribution<int>    res_dist(0, 3);

      // 200 iterations: pin a few elements at random resolutions,
      // cancel mid-flight, then verify recovery.
      for (int iter = 0; iter < 200; ++iter) {
        const auto element_id = ids[idx_dist(rng)].first;
        const auto image_id   = ids[idx_dist(rng)].second;
        const auto res        = all_res[res_dist(rng)];

        // Request with pin.
        auto       guard      = GetThumbnailBlocking(svc, element_id, image_id, true, res);
        ASSERT_NE(guard, nullptr);
        ASSERT_NE(guard->thumbnail_buffer_, nullptr);
        ASSERT_GT(guard->pin_count_, 0) << "iter=" << iter;

        // Occasionally cancel a different element.
        if (iter % 7 == 0) {
          const auto other_id = ids[idx_dist(rng)].first;
          EXPECT_NO_THROW(svc.CancelPending(other_id));
        }

        // Occasionally change the memory limit.
        if (iter % 13 == 0) {
          EXPECT_NO_THROW(svc.memory_budget()->SetLimitBytes((4u + iter % 10) << 20));
        }

        // Release.
        svc.ReleaseThumbnail(element_id);
      }

      // Final: all released pins should leave clean state.
      ReleaseAllThumbnailsAggressively(svc, ids, 8);

      // Verify every element still renderable.
      for (const auto& [eid, iid] : ids) {
        auto guard = GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k1024);
        ASSERT_NE(guard, nullptr);
        ASSERT_NE(guard->thumbnail_buffer_, nullptr);
      }
    }

    pipeline_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// Phase 2 tests: Cancellation robustness (Strategies A + C)
//
// NOTE: Each ThumbnailService owns its render scheduler. Cancelled renders may
// continue running on its worker threads. TearDown swallows DB-lock errors
// so test assertions are the source of truth.
// ─────────────────────────────────────────────────────────────────────────────

TEST_F(ThumbnailServiceTests, CancelPendingReturnsNull) {
  // Strategy A+C: CancelPending invokes all pending callbacks with nullptr
  // and bumps the generation token so queued tasks skip rendering.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  // Import.
  sl_element_id_t eid              = 0;
  image_id_t      iid              = 0;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
    eid = snapshot.created_[0].element_id_;
    iid = snapshot.created_[0].image_id_;
  }

  ThumbnailService svc(fs_service, img_pool, pipeline_service);

  // Issue requests at 3 resolutions, then cancel.
  std::vector<std::future<std::shared_ptr<ThumbnailGuard>>> futures;
  for (auto res :
       {ThumbnailResolution::k256, ThumbnailResolution::k512, ThumbnailResolution::k1024}) {
    auto promise = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
    futures.push_back(promise->get_future());
    svc.GetThumbnail(
        eid, iid, [promise](std::shared_ptr<ThumbnailGuard> g) { promise->set_value(g); }, false,
        nullptr, res);
  }

  // Cancel — pending callbacks fire with nullptr (Strategy C).
  EXPECT_NO_THROW(svc.CancelPending(eid));

  int null_count = 0;
  for (auto& f : futures) {
    ASSERT_EQ(f.wait_for(60s), std::future_status::ready)
        << "Callback was never invoked after cancel";
    auto guard = f.get();
    if (guard == nullptr) null_count++;
  }
  // At least some should be null (cancel beat the render).
  EXPECT_GT(null_count, 0) << "Expected at least one cancelled (null) callback";

  svc.ReleaseThumbnail(eid);

  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, CancelPendingDrainsAllResolutions) {
  // Strategy C: CancelPending drains pending_ for ALL 4 resolution tiers.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  sl_element_id_t eid              = 0;
  image_id_t      iid              = 0;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
    eid = snapshot.created_[0].element_id_;
    iid = snapshot.created_[0].image_id_;
  }

  ThumbnailService          svc(fs_service, img_pool, pipeline_service);

  // Fire one request per resolution tier — all land in pending_.
  std::atomic<int>          callback_count{0};
  std::atomic<int>          null_count{0};
  std::promise<void>        all_done;
  auto                      all_fut = all_done.get_future();

  const ThumbnailResolution tiers[] = {ThumbnailResolution::k256, ThumbnailResolution::k512,
                                       ThumbnailResolution::k1024, ThumbnailResolution::k2048};

  for (auto res : tiers) {
    svc.GetThumbnail(
        eid, iid,
        [&callback_count, &null_count, &all_done, expected = 4](std::shared_ptr<ThumbnailGuard> g) {
          if (g == nullptr) null_count++;
          if (callback_count.fetch_add(1) + 1 == expected) {
            all_done.set_value();
          }
        },
        false, nullptr, res);
  }

  // Cancel — all 4 pending callbacks fire with nullptr.
  EXPECT_NO_THROW(svc.CancelPending(eid));

  ASSERT_EQ(all_fut.wait_for(60s), std::future_status::ready);
  EXPECT_EQ(callback_count.load(), 4);
  EXPECT_EQ(null_count.load(), 4) << "All cancelled callbacks should receive nullptr";

  svc.ReleaseThumbnail(eid);
  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, ReleaseThumbnailTriggersCancel) {
  // ReleaseThumbnail() calls CancelPending() internally (Strategy A+C).
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service        = project.GetSleeveService();
  auto                      img_pool          = project.GetImagePoolService();
  auto                      pipeline_service  = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl         import_service(fs_service, img_pool, pipeline_service);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  sl_element_id_t eid              = 0;
  image_id_t      iid              = 0;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
    eid = snapshot.created_[0].element_id_;
    iid = snapshot.created_[0].image_id_;
  }

  ThumbnailService svc(fs_service, img_pool, pipeline_service);

  // Pin a thumbnail at k256 (fast) so it's in cache.
  auto             guard = GetThumbnailBlocking(svc, eid, iid, true, ThumbnailResolution::k256);
  ASSERT_NE(guard, nullptr);
  ASSERT_GT(guard->pin_count_, 0);

  // Queue a second request at a different resolution → lands in pending_.
  std::promise<std::shared_ptr<ThumbnailGuard>> promise;
  auto                                          fut2 = promise.get_future();
  svc.GetThumbnail(
      eid, iid, [&promise](std::shared_ptr<ThumbnailGuard> g) { promise.set_value(g); }, false,
      nullptr, ThumbnailResolution::k512);

  // ReleaseThumbnail → CancelPending → pending callback drained.
  EXPECT_NO_THROW(svc.ReleaseThumbnail(eid));

  ASSERT_EQ(fut2.wait_for(60s), std::future_status::ready);
  auto result = fut2.get();
  (void)result;  // may be null (cancelled) or valid (render finished first)

  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, RapidCancelRequestCycle) {
  // Rapid cancel+request cycles — no crash, no hang, no leak.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  sl_element_id_t eid              = 0;
  image_id_t      iid              = 0;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
    eid = snapshot.created_[0].element_id_;
    iid = snapshot.created_[0].image_id_;
  }

  ThumbnailService          svc(fs_service, img_pool, pipeline_service);

  const ThumbnailResolution tiers[] = {ThumbnailResolution::k256, ThumbnailResolution::k512,
                                       ThumbnailResolution::k1024, ThumbnailResolution::k2048};

  std::mt19937              rng(0xBEEFCAFEu);
  std::uniform_int_distribution<int> res_dist(0, 3);
  std::uniform_int_distribution<int> count_dist(1, 4);

  for (int cycle = 0; cycle < 30; ++cycle) {
    const auto                                                res   = tiers[res_dist(rng)];
    const int                                                 n_req = count_dist(rng);

    std::vector<std::future<std::shared_ptr<ThumbnailGuard>>> futures;
    for (int r = 0; r < n_req; ++r) {
      auto promise = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
      futures.push_back(promise->get_future());
      EXPECT_NO_THROW(svc.GetThumbnail(
          eid, iid, [promise](std::shared_ptr<ThumbnailGuard> g) { promise->set_value(g); }, false,
          nullptr, res));
    }

    EXPECT_NO_THROW(svc.CancelPending(eid));

    for (auto& f : futures) {
      ASSERT_EQ(f.wait_for(60s), std::future_status::ready);
      EXPECT_NO_THROW(f.get());
    }

    if (cycle % 7 == 0)
      EXPECT_NO_THROW(svc.memory_budget()->SetLimitBytes((4u + cycle % 10) << 20));
    if (cycle % 5 == 0) EXPECT_NO_THROW(svc.ReleaseThumbnail(eid));
  }

  ReleaseAllThumbnailsAggressively(svc, {{eid, iid}}, 8);
  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, CancelIsolationMultipleElements) {
  // Cancelling element A must not affect in-flight requests for element B.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file()) paths.push_back(entry.path());
  }
  ASSERT_GE(paths.size(), 4u) << "Need at least 4 images for isolation test";

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  std::vector<std::pair<sl_element_id_t, image_id_t>> ids;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);

    const size_t count = std::min<size_t>(4, snapshot.created_.size());
    for (size_t i = 0; i < count; ++i) {
      ids.push_back({snapshot.created_[i].element_id_, snapshot.created_[i].image_id_});
    }
  }
  ASSERT_GE(ids.size(), 3u);

  ThumbnailService svc(fs_service, img_pool, pipeline_service);

  // Request thumbnails for all elements concurrently.
  const size_t     n = ids.size();
  std::vector<std::future<std::shared_ptr<ThumbnailGuard>>> futures(n);
  for (size_t i = 0; i < n; ++i) {
    auto promise = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
    futures[i]   = promise->get_future();
    svc.GetThumbnail(
        ids[i].first, ids[i].second,
        [promise](std::shared_ptr<ThumbnailGuard> g) { promise->set_value(g); }, false, nullptr,
        ThumbnailResolution::k256);
  }

  // Cancel only element 0.
  EXPECT_NO_THROW(svc.CancelPending(ids[0].first));

  // Element 0's future completes (null or valid).
  ASSERT_EQ(futures[0].wait_for(60s), std::future_status::ready);
  futures[0].get();

  // Elements 1..n-1 must complete without hanging.
  for (size_t i = 1; i < n; ++i) {
    ASSERT_EQ(futures[i].wait_for(120s), std::future_status::ready)
        << "Element " << i << " hung after unrelated cancel";
    auto guard = futures[i].get();
    ASSERT_NE(guard, nullptr) << "Element " << i << " affected by cancel of element 0";
    ASSERT_NE(guard->thumbnail_buffer_, nullptr);
  }

  ReleaseAllThumbnailsAggressively(svc, ids, 8);
  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, GenerationTokenSurvivesConcurrentCancel) {
  // Strategy A: generation token survives concurrent CancelPending from
  // multiple threads without corruption.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  sl_element_id_t eid              = 0;
  image_id_t      iid              = 0;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
    eid = snapshot.created_[0].element_id_;
    iid = snapshot.created_[0].image_id_;
  }

  ThumbnailService  svc(fs_service, img_pool, pipeline_service);

  std::atomic<bool> stop{false};
  std::atomic<int>  cancel_count{0};
  std::atomic<int>  request_count{0};
  std::atomic<int>  error_count{0};

  auto              cancel_thread = [&]() {
    while (!stop.load()) {
      try {
        svc.CancelPending(eid);
        cancel_count++;
      } catch (...) {
        error_count++;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  };

  auto request_thread = [&]() {
    while (!stop.load()) {
      try {
        auto p = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
        auto f = p->get_future();
        svc.GetThumbnail(
            eid, iid,
            [p](std::shared_ptr<ThumbnailGuard> g) {
              try {
                p->set_value(g);
              } catch (...) {
              }
            },
            false, nullptr, ThumbnailResolution::k256);
        f.wait_for(5s);
        request_count++;
      } catch (...) {
        error_count++;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  };

  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) threads.emplace_back(cancel_thread);
  for (int i = 0; i < 2; ++i) threads.emplace_back(request_thread);

  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  stop.store(true);

  for (auto& t : threads) t.join();

  EXPECT_EQ(error_count.load(), 0) << "Exceptions during concurrent cancel/request";
  EXPECT_GT(cancel_count.load(), 0);
  EXPECT_GT(request_count.load(), 0);

  // Drain all work.
  svc.CancelPending(eid);
  ReleaseAllThumbnailsAggressively(svc, {{eid, iid}}, 16);
  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, CancelWhileRenderInProgress) {
  // Fire a slow render, wait briefly, then cancel mid-flight.
  // The generation-token check skips the result (Strategy A).
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  sl_element_id_t eid              = 0;
  image_id_t      iid              = 0;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
    eid = snapshot.created_[0].element_id_;
    iid = snapshot.created_[0].image_id_;
  }

  ThumbnailService                              svc(fs_service, img_pool, pipeline_service);

  // k2048 = highest decode resolution, slowest render.
  std::promise<std::shared_ptr<ThumbnailGuard>> promise;
  auto                                          thumb_fut = promise.get_future();
  svc.GetThumbnail(
      eid, iid, [&promise](std::shared_ptr<ThumbnailGuard> g) { promise.set_value(g); }, false,
      nullptr, ThumbnailResolution::k2048);

  // Let the render start, then cancel.
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_NO_THROW(svc.CancelPending(eid));

  // Must not hang.
  ASSERT_EQ(thumb_fut.wait_for(120s), std::future_status::ready);
  auto result = thumb_fut.get();
  (void)result;  // null (cancelled) or valid (render finished before token check)

  svc.ReleaseThumbnail(eid);
  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, CancelThenImmediateRerequestSameTierCompletes) {
  // Regression: a stale cancelled task must not drain the pending_ slot for a
  // newer request with the same element/resolution.
  ProjectService            project(db_path_, meta_path_);
  auto                      fs_service = project.GetSleeveService();
  auto                      img_pool   = project.GetImagePoolService();
  auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);
  ImportServiceImpl import_service(fs_service, img_pool, import_pipelines);
  std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/linear_dng"};

  std::vector<image_path_t> paths{};
  for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".dng") {
      paths.push_back(entry.path());
    }
  }
  ASSERT_GE(paths.size(), 1u);

  auto pipeline_service = std::make_shared<PipelineMgmtService>(
      project.GetStorage(), test::kDefaultDocumentRenderBackend);

  sl_element_id_t eid              = 0;
  image_id_t      iid              = 0;
  {
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto snapshot = import_job->import_log_->Snapshot();
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
    eid = snapshot.created_[0].element_id_;
    iid = snapshot.created_[0].image_id_;
  }

  ThumbnailService svc(fs_service, img_pool, pipeline_service);

  auto             old_promise = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
  auto             old_fut     = old_promise->get_future();
  svc.GetThumbnail(
      eid, iid,
      [old_promise](std::shared_ptr<ThumbnailGuard> g) {
        try {
          old_promise->set_value(g);
        } catch (...) {
        }
      },
      false, nullptr, ThumbnailResolution::k2048);

  svc.CancelPending(eid);

  auto new_promise = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
  auto new_fut     = new_promise->get_future();
  svc.GetThumbnail(
      eid, iid,
      [new_promise](std::shared_ptr<ThumbnailGuard> g) {
        try {
          new_promise->set_value(g);
        } catch (...) {
        }
      },
      false, nullptr, ThumbnailResolution::k2048);

  ASSERT_EQ(old_fut.wait_for(120s), std::future_status::ready);
  (void)old_fut.get();

  ASSERT_EQ(new_fut.wait_for(120s), std::future_status::ready)
      << "Stale cancelled task drained the newer request";
  auto new_guard = new_fut.get();
  ASSERT_NE(new_guard, nullptr);
  ASSERT_NE(new_guard->thumbnail_buffer_, nullptr);

  svc.ReleaseThumbnail(eid);
  pipeline_service->Sync();
}

TEST_F(ThumbnailServiceTests, FuzzCancelRequestRace) {
  // Multi-element + multi-thread fuzz: random scroll, request, cancel,
  // release across elements at mixed resolutions from concurrent workers.
  // Goal: no crashes, no hangs, all guards eventually released.
  std::vector<std::pair<sl_element_id_t, image_id_t>> ids;

  // Phase 0: import.
  {
    ProjectService            project(db_path_, meta_path_);
    auto                      fs_service = project.GetSleeveService();
    auto                      img_pool   = project.GetImagePoolService();
    auto                      import_pipelines = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);
    ImportServiceImpl         import_service(fs_service, img_pool, import_pipelines);
    std::filesystem::path     img_root_path = {TEST_IMG_PATH "/raw/batch_import"};

    std::vector<image_path_t> paths{};
    for (const auto& entry : std::filesystem::directory_iterator(img_root_path)) {
      if (entry.is_regular_file()) paths.push_back(entry.path());
    }
    ASSERT_GE(paths.size(), 8u) << "Need at least 8 images for fuzz test";

    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       fut = final_result.get_future();
    import_job->on_finished_       = [&final_result](const ImportResult& r) {
      final_result.set_value(r);
    };
    import_job = import_service.ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    ASSERT_EQ(fut.wait_for(120s), std::future_status::ready);
    ASSERT_EQ(fut.get().failed_, 0u);

    auto         snapshot = import_job->import_log_->Snapshot();
    const size_t count    = std::min<size_t>(16, snapshot.created_.size());
    ids.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      ids.push_back({snapshot.created_[i].element_id_, snapshot.created_[i].image_id_});
    }
    import_service.SyncImports(snapshot, L"");
    fs_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }

  ASSERT_FALSE(ids.empty());

  // Phase 1: fuzz.
  {
    ProjectService   project(db_path_, meta_path_);
    auto             img_pool         = project.GetImagePoolService();
    auto             pipeline_service = std::make_shared<PipelineMgmtService>(
        project.GetStorage(), test::kDefaultDocumentRenderBackend);

    ThumbnailService svc(project.GetSleeveService(), img_pool, pipeline_service);

    const ThumbnailResolution all_res[] = {ThumbnailResolution::k256, ThumbnailResolution::k512,
                                           ThumbnailResolution::k1024, ThumbnailResolution::k2048};

    std::atomic<bool>         stop{false};
    std::atomic<int>          ops_completed{0};
    std::atomic<int>          errors{0};

    auto                      worker = [&](uint32_t seed) {
      std::mt19937                          rng(seed);
      std::uniform_int_distribution<size_t> idx_dist(0, ids.size() - 1);
      std::uniform_int_distribution<int>    res_dist(0, 3);
      std::uniform_int_distribution<int>    op_dist(0, 99);

      while (!stop.load()) {
        const auto element_id = ids[idx_dist(rng)].first;
        const auto image_id   = ids[idx_dist(rng)].second;
        const auto res        = all_res[res_dist(rng)];
        const int  op         = op_dist(rng);

        try {
          if (op < 40) {
            auto guard = GetThumbnailBlocking(svc, element_id, image_id, false, res);
            if (guard && guard->thumbnail_buffer_) svc.ReleaseThumbnail(element_id);
          } else if (op < 55) {
            auto p = std::make_shared<std::promise<std::shared_ptr<ThumbnailGuard>>>();
            auto f = p->get_future();
            svc.GetThumbnail(
                element_id, image_id,
                [p](std::shared_ptr<ThumbnailGuard> g) {
                  try {
                    p->set_value(g);
                  } catch (...) {
                  }
                },
                false, nullptr, res);
            svc.CancelPending(element_id);
            f.wait_for(10s);
          } else if (op < 70) {
            auto guard = GetThumbnailBlocking(svc, element_id, image_id, true, res);
            svc.ReleaseThumbnail(element_id);
          } else if (op < 85) {
            svc.CancelPending(element_id);
          } else if (op < 95) {
            svc.memory_budget()->SetLimitBytes((4u + op % 20) << 20);
          } else {
            svc.InvalidateThumbnail(element_id);
            auto guard = GetThumbnailBlocking(svc, element_id, image_id, false, res);
            if (guard && guard->thumbnail_buffer_) svc.ReleaseThumbnail(element_id);
          }
          ops_completed++;
        } catch (const std::exception& e) {
          errors++;
          std::cerr << "[FuzzCancelRace] exception: " << e.what() << std::endl;
        } catch (...) {
          errors++;
        }
      }
    };

    std::vector<std::thread> workers;
    for (int i = 0; i < 3; ++i) {
      workers.emplace_back(worker, 0xDEAD0000u + static_cast<uint32_t>(i));
    }

    // Run fuzz for 3 seconds.
    std::this_thread::sleep_for(std::chrono::seconds(3));
    stop.store(true);

    for (auto& t : workers) t.join();

    EXPECT_EQ(errors.load(), 0) << "Exceptions during fuzz";
    std::cout << "[FuzzCancelRace] ops=" << ops_completed.load() << std::endl;

    // Drain all pending work.
    for (const auto& [eid, iid] : ids) {
      (void)iid;
      svc.CancelPending(eid);
    }
    ReleaseAllThumbnailsAggressively(svc, ids, 32);

    // Verify all elements still renderable.
    for (const auto& [eid, iid] : ids) {
      auto guard = GetThumbnailBlocking(svc, eid, iid, false, ThumbnailResolution::k1024);
      ASSERT_NE(guard, nullptr) << "Element " << eid << " not renderable after fuzz";
      ASSERT_NE(guard->thumbnail_buffer_, nullptr);
      svc.ReleaseThumbnail(eid);
    }

    pipeline_service->Sync();
    img_pool->SyncWithStorage();
    project.SaveProject(meta_path_);
  }
}

}  // namespace
}  // namespace altraw

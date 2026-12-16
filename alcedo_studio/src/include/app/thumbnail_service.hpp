//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "app/image_pool_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/sleeve_service.hpp"
#include "app/thumbnail_memory_budget.hpp"
#include "app/thumbnail_types.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "image/image_buffer.hpp"
#include "io/image/export_color_profile_config.hpp"
#include "type/type.hpp"
#include "ui/edit_viewer/frame_sink.hpp"

namespace alcedo {
class ThumbnailDiskCacheService;
}  // namespace alcedo

namespace alcedo {

struct ThumbnailGuard {
  std::unique_ptr<ImageBuffer> thumbnail_buffer_   = nullptr;
  int                          pin_count_          = 0;
  /// Output encoding of the pixels of `thumbnail_buffer_`: the DRT node of the committed snapshot
  /// that the thumbnail shows (@ref ThumbnailEncodingOf). A disk cache hit reports the same
  /// encoding, because the disk cache key is the history of that snapshot.
  ViewerDisplayConfig          encoding{};

  ThumbnailGuard()                                 = default;
  ~ThumbnailGuard()                                = default;

  // Non-copyable
  ThumbnailGuard(const ThumbnailGuard&)            = delete;
  ThumbnailGuard& operator=(const ThumbnailGuard&) = delete;

  // Movable
  ThumbnailGuard(ThumbnailGuard&&)                 = default;
  ThumbnailGuard& operator=(ThumbnailGuard&&)      = default;
};

enum class ThumbnailRequestStatus {
  kReady,
  kCanceled,
  kError,
};

/**
 * @brief The order of the waiting thumbnail work (#1552).
 *
 * The lookup stage and the decode stage start the waiting request of the highest priority first,
 * and the requests of one priority in the order of their arrival. A master render (#1548) comes
 * after every thumbnail request.
 */
enum class ThumbnailRequestPriority : std::uint8_t {
  kMaster   = 0,  ///< A master render of the disk cache.
  kPrefetch = 1,  ///< A photo of the rows ahead of a view or behind it.
  kVisible  = 2,  ///< A photo that a view shows.
};

struct ThumbnailRequestResult {
  std::shared_ptr<ThumbnailGuard> guard{};
  ThumbnailRequestStatus          status = ThumbnailRequestStatus::kError;
  std::string                     message{};
  ThumbnailCacheKey               key{};
};

/**
 * @brief The output encoding of a thumbnail of @p snapshot.
 *
 * A thumbnail render sets no output color override, so its pixels have the encoding of the DRT
 * node of the document, as the renderer reports for each render; the default encoding when the
 * document has no DRT node.
 */
[[nodiscard]] auto ThumbnailEncodingOf(const PipelineGraphSnapshot& snapshot)
    -> ViewerDisplayConfig;

using ThumbnailCallback       = std::function<void(std::shared_ptr<ThumbnailGuard>)>;
using ThumbnailResultCallback = std::function<void(ThumbnailRequestResult)>;
using CallbackDispatcher      = std::function<void(std::function<void()>)>;

/// The document of one preview render (ThumbnailService::RenderPreview) and its output encoding.
struct ThumbnailPreviewDocument {
  /// The frozen document to render. Required.
  std::shared_ptr<const PipelineGraphSnapshot> snapshot;
  /// Output encoding of the render; nullopt renders with the DRT of the document.
  std::optional<ExportColorProfileConfig>      output_color;
};

/// Outcome of one preview render, delivered once.
struct ThumbnailPreviewResult {
  /// kReady with pixels, or kError with the real reason in @ref message.
  ThumbnailRequestStatus       status = ThumbnailRequestStatus::kError;
  std::string                  message;
  /// RGBA8 host pixels; set only when kReady. Owned by the receiver; the service keeps no copy.
  std::shared_ptr<ImageBuffer> pixels;
  /// Output encoding of @ref pixels: the override of the document, or its DRT.
  ViewerDisplayConfig          encoding{};
};

/**
 * @brief One preview render of a library photo (ThumbnailService::RenderPreview).
 *
 * The edit presets plan (PS4, step 3): the Apply Preset dialog shows each preset on a library
 * photo that the editor does not hold.
 */
struct ThumbnailPreviewRequest {
  sl_element_id_t     element_id = 0;
  image_id_t          image_id   = 0;
  /// Size tier of the render: its long edge and its RAW decode resolution.
  ThumbnailResolution resolution = ThumbnailResolution::k256;
  /**
   * Runs once on a lookup worker of the service with the committed snapshot of the photo (its
   * active Version) and returns the document to render. Throws with the real reason; the
   * request then completes with kError.
   */
  std::function<ThumbnailPreviewDocument(
      const std::shared_ptr<const PipelineGraphSnapshot>& committed)>
                                              build_document;
  /// Receives the result once, on a worker of the service. Required.
  std::function<void(ThumbnailPreviewResult)> on_complete;
};

/**
 * @brief Renders thumbnails of committed image states.
 *
 * Every render reads the committed pipeline graph snapshot of the image
 * (@ref PipelineMgmtService::AcquireCommittedSnapshot): uncommitted editor values never reach a
 * thumbnail or the disk cache, and the disk cache key is the snapshot's
 * history label (head and chain).
 *
 * Owns its own renderers: a fixed pool of batch executors (@ref kDefaultBatchExecutorCount) and a
 * scheduler with one worker per executor. It never takes the editor's render lock and never
 * renders on the editor's executor.
 *
 * Request flow: memory cache → lookup worker (history label, disk cache read of the tier, then a
 * stored larger tier of the same edit version scaled down, then the committed snapshot) → batch
 * render → RGBA8 display buffer → disk cache write → callback. Each delivered guard reports the
 * output encoding of its pixels (@ref ThumbnailGuard::encoding).
 *
 * Order (#1552): the lookup stage and the decode stage each keep their waiting requests. A free
 * worker takes the waiting request of the highest ThumbnailRequestPriority, the oldest first;
 * the decode stage takes it when a decode slot is free. A canceled request leaves its stage
 * without a decode. A lookup worker takes up to 8 waiting requests at once.
 *
 * Lookup (#1579): the worker reads the history labels of its requests with one storage query
 * (PipelineMgmtService::ListCommittedLabels). A disk cache entry stores the output encoding of
 * its pixels, so a stored tier serves with no committed snapshot. Only the requests that need a
 * render build their snapshots, with one storage read for all of them
 * (PipelineMgmtService::AcquireCommittedSnapshots).
 *
 * A larger tier (#1547): when the memory cache and the disk cache have no entry of the requested
 * tier, the lookup worker looks for the nearest larger tier of the same photo and the same edit
 * version (the history label of the committed snapshot), first in the memory cache, then in the
 * disk cache. It scales that entry down to the size of a render of the requested tier and
 * delivers it with the encoding of the entry: no decode and no render run. The scaled pixels go
 * into the memory cache only. A larger tier never comes from a smaller one.
 *
 * The master (#1548): the disk cache keeps one entry of @ref kThumbnailMasterResolution for each
 * edit version of a photo, and the tiers of @ref IsServedFromThumbnailMaster come from it by the
 * scale-down above. A request for such a tier without a stored master still renders its own tier
 * first. After its delivery from a render or from a stored entry smaller than the master, the
 * photo waits for a master render. The service starts one master render at a time, when no
 * thumbnail request waits and none arrived or ended for @ref kMasterRenderIdleDelay, so a
 * thumbnail request always goes before a waiting master render. A master render ends without
 * pixels when no tier of its photo has a pin, or when InvalidateThumbnail or the photo-wide
 * CancelPending runs for the photo. Its pixels go to the disk cache only: the memory cache does
 * not change.
 */
class ThumbnailService {
 private:
  struct State;
  std::shared_ptr<State> state_;

 public:
  /// Batch executors (and render workers) of one service unless the caller asks for another count.
  static constexpr std::size_t kDefaultBatchExecutorCount = 2;

  /// The time without a thumbnail request that arrives or ends before a master render starts
  /// (#1548). A scroll asks for new photos at short intervals; the delay keeps the master renders
  /// out of the gaps between its requests.
  static constexpr std::chrono::milliseconds kMasterRenderIdleDelay{300};

  ThumbnailService() = delete;
  /**
   * @param batch_executor_count Number of batch executors and render workers; at least 1. Each
   *        executor creates its GPU device on first use with the pipeline service's accelerator
   *        preference at construction time.
   */
  ThumbnailService(std::shared_ptr<SleeveServiceImpl>   sleeve_service,
                   std::shared_ptr<ImagePoolService>    image_pool_service,
                   std::shared_ptr<PipelineMgmtService> pipeline_service,
                   std::shared_ptr<Storage>             storage_service      = nullptr,
                   const std::string&                   project_uuid         = {},
                   const std::filesystem::path&         thumbnail_cache_root = {},
                   std::size_t batch_executor_count = kDefaultBatchExecutorCount);
  /// Drops queued work, waits for running renders, and releases the executors.
  ~ThumbnailService();

  ThumbnailService(const ThumbnailService&)                    = delete;
  auto operator=(const ThumbnailService&) -> ThumbnailService& = delete;

  // Request a thumbnail for the given element/image pair.
  // resolution selects the desired fixed tier (256, 512, 1024, 2048).
  void GetThumbnail(sl_element_id_t id, image_id_t image_id, ThumbnailCallback callback,
                    bool pin_if_found = true, CallbackDispatcher dispatcher = nullptr,
                    ThumbnailResolution resolution = ThumbnailResolution::k1024);

  // Request a thumbnail and receive a detailed result that distinguishes cancellation from
  // render/load failures; GetThumbnail keeps the guard/null callback behavior.
  // @p priority orders the request among the waiting work (ThumbnailRequestPriority). A request
  // of a key that already waits raises the priority of the waiting request to @p priority when
  // it is higher.
  void GetThumbnailDetailed(sl_element_id_t id, image_id_t image_id,
                            ThumbnailResultCallback callback, bool pin_if_found = true,
                            CallbackDispatcher       dispatcher = nullptr,
                            ThumbnailResolution      resolution = ThumbnailResolution::k1024,
                            ThumbnailRequestPriority priority   = ThumbnailRequestPriority::kVisible);

  /**
   * @brief Change the priority of the waiting request of @p key (#1552).
   *
   * A request that has not started its lookup or its decode takes its place among the waiting
   * work by @p priority. A key without a waiting request changes nothing.
   * @thread Any thread.
   */
  void SetRequestPriority(const ThumbnailCacheKey& key, ThumbnailRequestPriority priority);

  /**
   * @brief Render a caller document of one photo and hand the pixels to the caller.
   *
   * The render takes the lookup, decode, and render stages and the batch executors of a
   * thumbnail: the committed snapshot of @p request.element_id goes to
   * ThumbnailPreviewRequest::build_document, and the returned document renders at the tier of
   * @p request.resolution. The pixels go to @p request.on_complete only: the memory cache and the
   * disk cache of the thumbnails do not change, and the request is not one of the pending
   * thumbnail requests, so CancelPending and InvalidateThumbnail do not end it.
   *
   * Thread: any thread. @p request.on_complete runs on a worker of the service.
   * @throws std::invalid_argument when build_document or on_complete is missing;
   *         std::runtime_error when the services are not initialized.
   */
  void RenderPreview(ThumbnailPreviewRequest request);

  // Cancel a pending thumbnail request for one element/resolution key.
  // Also increments the key generation token so queued tasks skip execution.
  void CancelPending(const ThumbnailCacheKey& key);

  // Cancel all pending thumbnail requests for the given element at all resolutions.
  // Use this only for content-level invalidation, deletion, or full element teardown.
  void CancelPending(sl_element_id_t sleeve_element_id);

  // Force the cached thumbnail for this sleeve element to be discarded.
  // Next GetThumbnail() will re-render via pipeline. A pending request of the element at any
  // tier ends: each of its callbacks receives kCanceled, as with CancelPending.
  void InvalidateThumbnail(sl_element_id_t sleeve_element_id);

  // Cancel the pending request of one element/resolution key and drop one pin of its cached
  // entry. An entry without pins stays in the memory cache until the byte limit removes it.
  void ReleaseThumbnail(const ThumbnailCacheKey& key);

  // Release all resolution tiers for an element.
  // Use this only for full element teardown or legacy callers.
  void ReleaseThumbnail(sl_element_id_t sleeve_element_id);

  /**
   * @brief The byte limit of all thumbnail pixels of the process (#1549).
   *
   * The service computes the limit one time at its construction
   * (ThumbnailMemoryLimitBytes of the physical memory). The memory cache counts each entry with
   * the size of its pixel buffer; another holder of thumbnail pixels reports its bytes to the
   * budget (ThumbnailMemoryBudget::AddHeldBytes). When the sum is above the limit, the cache
   * removes unpinned entries of the least recent use. A pinned entry stays, and a release that
   * ends the last pin keeps the entry as an unpinned one.
   * @thread Any thread.
   */
  [[nodiscard]] auto memory_budget() const -> std::shared_ptr<ThumbnailMemoryBudget>;

  /// State of the memory cache. Thread: any thread.
  struct MemoryCacheStats {
    /// The limit of the budget.
    std::size_t limit_bytes    = 0;
    /// Bytes of the pixel buffers of the cache entries.
    std::size_t cache_bytes    = 0;
    /// Bytes that the other holders report to the budget.
    std::size_t held_bytes     = 0;
    std::size_t entries        = 0;
    std::size_t pinned_entries = 0;
    /// Calls of GetThumbnail and GetThumbnailDetailed since the construction.
    uint64_t    requests       = 0;
    /// Requests that the memory cache answered.
    uint64_t    memory_hits    = 0;
  };
  [[nodiscard]] auto GetMemoryCacheStats() const -> MemoryCacheStats;

  // ── Phase 4: Disk cache configuration & operations ──────────────────
  void SetDiskCacheEnabled(bool enabled);
  bool IsDiskCacheEnabled() const;
  void SetDiskCacheRoot(const std::filesystem::path& cache_root);
  std::filesystem::path GetDiskCacheRoot() const;
  void                  SetDiskCacheMaxEntries(size_t max_entries);
  size_t                GetDiskCacheMaxEntries() const;
  void                  SetDiskCacheJpegQuality(int quality);
  int                   GetDiskCacheJpegQuality() const;
  void                  SetDiskCacheWebPQuality(int quality);
  int                   GetDiskCacheWebPQuality() const;

  void                  ClearAllDiskCache();
  void                  ClearProjectDiskCache();
  void                  FlushDiskCacheMetadata();

  struct DiskCacheStats {
    size_t      total_entries    = 0;
    size_t      total_size_bytes = 0;
    size_t      hit_count        = 0;
    size_t      miss_count       = 0;
    size_t      max_entries      = 0;
    bool        enabled          = true;
    std::string cache_root_path;
  };
  DiskCacheStats GetDiskCacheStats() const;

  /// Work that the renditions of this service did since its construction. A frame-time
  /// measurement (#1545) reads it before and after an operation; the difference is the work that
  /// the operation started. Preview renders (RenderPreview) count too.
  struct RenditionWorkCounts {
    /// Source files decoded: a RAW decode or a raster decode, one for each render.
    uint64_t source_decodes   = 0;
    /// Pipeline renders that produced pixels.
    uint64_t pipeline_renders = 0;
    /// Thumbnails delivered from a stored larger tier, scaled down (#1547).
    uint64_t tier_scales      = 0;
    /// Master renders (#1548) that produced pixels. Their decodes and renders are also in
    /// source_decodes and pipeline_renders.
    uint64_t master_renders   = 0;
  };
  /// Thread: any thread.
  [[nodiscard]] auto GetRenditionWorkCounts() const -> RenditionWorkCounts;

  /// The photos that wait for a master render, with the one that renders now (#1548). A photo
  /// without a pin still counts until the scheduler reaches it. Thread: any thread.
  [[nodiscard]] auto GetWaitingMasterRenders() const -> std::size_t;
};

};  // namespace alcedo

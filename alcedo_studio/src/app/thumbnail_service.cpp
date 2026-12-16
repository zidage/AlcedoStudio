//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/thumbnail_service.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <format>
#include <list>
#include <memory>
#include <mutex>
#include <opencv2/imgproc.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/batch_executor_pool.hpp"
#include "app/pipeline_service.hpp"
#include "app/thumbnail_disk_cache_service.hpp"
#include "concurrency/thread_pool.hpp"
#include "edit/input/raster_input_loader.hpp"
#include "edit/input/raw_input_loader.hpp"
#include "edit/runtime/drt_display.hpp"
#include "io/image/image_loader.hpp"
#include "renderer/pipeline_scheduler.hpp"
#include "renderer/pipeline_task.hpp"

namespace alcedo {
namespace {

// Map ThumbnailResolution to the max_edge value for SetRenderRes.
constexpr uint32_t ResolutionToMaxEdge(ThumbnailResolution res) {
  return static_cast<uint32_t>(res);
}

// Map ThumbnailResolution to the appropriate DecodeRes for RAW decoding.
constexpr DecodeRes ResolutionToDecodeRes(ThumbnailResolution res) {
  switch (res) {
    case ThumbnailResolution::k256:
      return DecodeRes::EIGHTH;
    case ThumbnailResolution::k512:
      return DecodeRes::QUARTER;
    case ThumbnailResolution::k1024:
      return DecodeRes::QUARTER;
    case ThumbnailResolution::k2048:
      return DecodeRes::HALF;
  }
  return DecodeRes::QUARTER;
}

/// Disk cache schema. 3: entries are keyed by the committed snapshot's head and chain. 4: a
/// document made before ALDRT renders with ALDRT and keeps its history (ALDRT plan, section 2.3,
/// rule 8), so the entries of schema 3 show a rendering that the document no longer has. 5: each
/// entry stores the output encoding of its pixels, so a hit needs no committed snapshot (#1579);
/// the entries of schema 4 have none.
constexpr uint32_t kDiskCacheSchemaVersion = 5;

/// RAW decode workers. Decode is CPU work, so it runs here and not on the render executors.
/// Each decode holds the encoded file and LibRaw's full-size CFA (about 75 MB for 20 MP), so the
/// count stays small.
auto ThumbnailDecodeWorkerCount() -> std::size_t {
  const std::size_t cores = std::max(1U, std::thread::hardware_concurrency());
  return std::clamp<std::size_t>(cores / 2, 2, 6);
}

/// Lookup workers: the committed snapshot and the disk cache read of each request (#1552). The
/// storage reads of the snapshots run under the database lock; the parse of the stored documents,
/// the disk cache read, and its decode run on the workers at once.
constexpr std::size_t kLookupWorkerCount = 4;

/// Waiting requests that a lookup worker takes at once: their snapshots come from one storage
/// read (#1552). A wheel scroll at 14 columns pins a row of 14 photos in one pass.
constexpr std::size_t kLookupBatchSize = 8;

/// The memory limit of the thumbnail pixels (#1549), read one time for the process.
auto DefaultThumbnailMemoryLimit() -> std::size_t {
  static const std::size_t limit =
      static_cast<std::size_t>(ThumbnailMemoryLimitBytes(PhysicalMemoryBytes()));
  return limit;
}

void DispatchThumbnailResultCallback(const ThumbnailResultCallback& callback,
                                     const CallbackDispatcher&      dispatcher,
                                     ThumbnailRequestResult         result) {
  if (!callback) {
    return;
  }

  try {
    if (dispatcher) {
      dispatcher([callback, result = std::move(result)]() mutable { callback(std::move(result)); });
    } else {
      callback(std::move(result));
    }
  } catch (...) {
  }
}

auto ConvertThumbnailMatToRgba8(const cv::Mat& src) -> cv::Mat {
  if (src.empty()) {
    return {};
  }

  const int channels = src.channels();
  if (channels != 1 && channels != 3 && channels != 4) {
    return {};
  }

  cv::Mat src8;
  if (src.depth() == CV_8U) {
    src8 = src;
  } else if (src.depth() == CV_32F) {
    src.convertTo(src8, CV_MAKETYPE(CV_8U, channels), 255.0);
  } else {
    src.convertTo(src8, CV_MAKETYPE(CV_8U, channels));
  }

  cv::Mat rgba8;
  switch (channels) {
    case 1:
      cv::cvtColor(src8, rgba8, cv::COLOR_GRAY2RGBA);
      break;
    case 3:
      cv::cvtColor(src8, rgba8, src.depth() == CV_32F ? cv::COLOR_RGB2RGBA : cv::COLOR_BGR2RGBA);
      break;
    case 4:
      rgba8 = src8;
      break;
    default:
      return {};
  }

  return rgba8.isContinuous() ? rgba8 : rgba8.clone();
}

auto MakeDisplayCacheThumbnailBuffer(ImageBuffer& source) -> std::unique_ptr<ImageBuffer> {
  if (!source.cpu_data_valid_) {
    if (!source.gpu_data_valid_) {
      return nullptr;
    }
    source.SyncToCPU();
  }

  cv::Mat rgba8 = ConvertThumbnailMatToRgba8(source.GetCPUData());
  if (rgba8.empty() || rgba8.type() != CV_8UC4) {
    return nullptr;
  }
  return std::make_unique<ImageBuffer>(std::move(rgba8));
}

/**
 * @brief Scale the RGBA8 display pixels of a larger tier to the size of a render of @p resolution.
 *
 * The size follows the rule of a thumbnail render (ClampMaxEdge of the render geometry): the long
 * edge at most the tier, the aspect of @p source, each side rounded to the nearest pixel. A
 * source with a long edge at most the tier keeps its size. The area filter averages the stored
 * display code values, so the result has the encoding of @p source (#1547).
 * @return Null when @p source is not RGBA8.
 */
auto ScaleDisplayPixelsToTier(const cv::Mat& source, ThumbnailResolution resolution)
    -> std::unique_ptr<ImageBuffer> {
  if (source.empty() || source.type() != CV_8UC4) {
    return nullptr;
  }
  const auto max_edge  = static_cast<int>(ResolutionToMaxEdge(resolution));
  const int  long_edge = std::max(source.cols, source.rows);
  cv::Mat    scaled;
  if (long_edge <= max_edge) {
    scaled = source.clone();
  } else {
    const float scale = static_cast<float>(max_edge) / static_cast<float>(long_edge);
    const auto  width =
        static_cast<int>(std::max(1L, std::lround(static_cast<float>(source.cols) * scale)));
    const auto height =
        static_cast<int>(std::max(1L, std::lround(static_cast<float>(source.rows) * scale)));
    cv::resize(source, scaled, cv::Size(width, height), 0.0, 0.0, cv::INTER_AREA);
  }
  return std::make_unique<ImageBuffer>(std::move(scaled));
}

/// Disk cache label of an edit version: its head (or "root" before the first commit) and its
/// transaction chain, which folds the root identity and every first-parent commit.
auto HistoryLabelText(const CommittedHistoryLabel& label) -> std::string {
  return (label.head.has_value() ? label.head->ToString() : std::string{"root"}) + ":" +
         label.chain.ToString();
}

/// @ref HistoryLabelText of a committed snapshot.
auto HistoryLabelTextOf(const PipelineGraphSnapshot& snapshot) -> std::string {
  return HistoryLabelText(CommittedHistoryLabel{.head = snapshot.Head(), .chain = snapshot.Chain()});
}

constexpr ThumbnailResolution kAllThumbnailResolutions[] = {
    ThumbnailResolution::k256,
    ThumbnailResolution::k512,
    ThumbnailResolution::k1024,
    ThumbnailResolution::k2048,
};

/**
 * @brief One thumbnail request between lookup and delivery.
 *
 * Exactly one of @ref DeliverPixels and @ref Fail takes effect; later calls do nothing.
 */
struct RenditionRequest {
  sl_element_id_t           element_id = 0;
  image_id_t                image_id   = 0;
  ThumbnailResolution       resolution = ThumbnailResolution::k1024;
  std::function<bool()>     canceled;
  /// A preview render (ThumbnailService::RenderPreview): builds the rendered document from the
  /// committed snapshot. Empty for a thumbnail, which renders the committed snapshot itself.
  std::function<ThumbnailPreviewDocument(const std::shared_ptr<const PipelineGraphSnapshot>&)>
                                          build_document;
  /// Output encoding of the render; set by the lookup stage of a preview render only.
  std::optional<ExportColorProfileConfig> output_color;
  /// A master render (#1548): renders the master tier for the disk cache only. It reads no
  /// stored entry and ends with no render when the master of its edit version is stored.
  bool                                    master_render = false;
  /// Edit version of the delivered pixels: the history label of the committed snapshot
  /// (HistoryLabelText). Set by the lookup stage of a thumbnail, from the stored labels before
  /// any snapshot build (#1579).
  std::string                             history_label;
  /// Takes the RGBA8 display buffer, the output encoding of its pixels, and their edit version
  /// (@ref history_label). Returns the guard that now owns it, or null when the requester no
  /// longer wants it; only an owned buffer is written to the disk cache.
  std::function<std::shared_ptr<ThumbnailGuard>(std::unique_ptr<ImageBuffer>,
                                                const ViewerDisplayConfig&, const std::string&)>
                                                           on_pixels;
  std::function<void(ThumbnailRequestStatus, std::string)> on_failure;
  std::atomic<bool>                                        finished{false};
  /// The ThumbnailRequestPriority of the request (#1552); shared with the later requests of the
  /// same key, so SetRequestPriority reaches the waiting request. Null: kVisible.
  std::shared_ptr<std::atomic<std::uint8_t>>               priority;
  /// Arrival order among the requests of one priority; set when the lookup stage takes it.
  uint64_t                                                 sequence = 0;

  [[nodiscard]] auto Priority() const -> std::uint8_t {
    return priority ? priority->load(std::memory_order_relaxed)
                    : static_cast<std::uint8_t>(ThumbnailRequestPriority::kVisible);
  }

  [[nodiscard]] auto IsCanceled() const -> bool {
    try {
      return canceled && canceled();
    } catch (...) {
      return true;
    }
  }

  auto DeliverPixels(std::unique_ptr<ImageBuffer> pixels, const ViewerDisplayConfig& encoding)
      -> std::shared_ptr<ThumbnailGuard> {
    if (finished.exchange(true)) {
      return nullptr;
    }
    return on_pixels ? on_pixels(std::move(pixels), encoding, history_label) : nullptr;
  }

  void Fail(ThumbnailRequestStatus status, std::string message) {
    if (finished.exchange(true)) {
      return;
    }
    if (on_failure) {
      on_failure(status, std::move(message));
    }
  }

  /// Fail as canceled when the requester canceled, otherwise as an error with @p message.
  void FailCanceledOr(std::string message) {
    if (IsCanceled()) {
      Fail(ThumbnailRequestStatus::kCanceled, "Request was canceled.");
    } else {
      Fail(ThumbnailRequestStatus::kError, std::move(message));
    }
  }
};

}  // namespace

auto ThumbnailEncodingOf(const PipelineGraphSnapshot& snapshot) -> ViewerDisplayConfig {
  // The same rule as the renderer for a request without an output color override.
  if (const auto* drt = snapshot.Document().Drt()) {
    return ViewerDisplayConfigFromDrt(drt->Params().Params());
  }
  return {};
}

namespace {

/// Output encoding of a render of @p snapshot with @p output_color: the rule of the renderer.
auto RenditionEncodingOf(const PipelineGraphSnapshot&                   snapshot,
                         const std::optional<ExportColorProfileConfig>& output_color)
    -> ViewerDisplayConfig {
  if (!output_color.has_value()) {
    return ThumbnailEncodingOf(snapshot);
  }
  ViewerDisplayConfig encoding{};
  encoding.encoding_space = output_color->encoding_space;
  encoding.encoding_eotf  = output_color->encoding_eotf;
  encoding.peak_luminance = output_color->peak_luminance;
  return encoding;
}

}  // namespace

struct ThumbnailService::State {
  struct PendingCallback {
    ThumbnailResultCallback callback_{};
    CallbackDispatcher      dispatcher_{};
    ThumbnailCacheKey       key_{};
  };

  std::shared_ptr<SleeveServiceImpl>             sleeve_service_     = nullptr;
  std::shared_ptr<ImagePoolService>              image_pool_service_ = nullptr;
  std::shared_ptr<PipelineMgmtService>           pipeline_service_   = nullptr;
  std::shared_ptr<Storage>                       storage_            = nullptr;
  std::string                                    project_uuid_;
  std::unique_ptr<ThumbnailDiskCacheService>     disk_cache_service_;
  BatchExecutorPool                              executors_;
  // Render workers, one per batch executor.
  PipelineScheduler                              render_scheduler_;
  // Snapshot acquisition and disk cache reads, off the caller's thread.
  ThreadPool                                     lookup_thread_pool_;
  // RAW decode of disk cache misses, ahead of the render workers.
  ThreadPool                                     decode_thread_pool_;

  // ── Waiting work of the lookup and decode stages (#1552); under stage_mutex_ ──
  // Each queued pool task takes the waiting request of the highest priority (TakeNextLocked), so
  // the pools run the work in priority order and not in the order of submission.
  struct DecodeJob {
    std::shared_ptr<RenditionRequest>            request;
    std::shared_ptr<const PipelineGraphSnapshot> snapshot;
    std::optional<ThumbnailDiskCacheKey>         disk_key;
  };
  std::mutex                                     stage_mutex_;
  std::vector<std::shared_ptr<RenditionRequest>> lookup_waiting_;
  std::vector<DecodeJob>                         decode_waiting_;
  uint64_t                                       stage_sequence_ = 0;

  /// Index of the entry of @p waiting to take next: the highest priority, then the oldest; -1
  /// for none. @p request_of gives the request of an entry.
  template <typename T, typename RequestOf>
  static auto NextWaitingIndex(const std::vector<T>& waiting, RequestOf request_of)
      -> std::ptrdiff_t {
    std::ptrdiff_t best = -1;
    for (std::size_t i = 0; i < waiting.size(); ++i) {
      const RenditionRequest& candidate = request_of(waiting[i]);
      if (best < 0) {
        best = static_cast<std::ptrdiff_t>(i);
        continue;
      }
      const RenditionRequest& chosen = request_of(waiting[static_cast<std::size_t>(best)]);
      const auto              p      = candidate.Priority();
      const auto              q      = chosen.Priority();
      if (p > q || (p == q && candidate.sequence < chosen.sequence)) {
        best = static_cast<std::ptrdiff_t>(i);
      }
    }
    return best;
  }

  /// Remove and return the entry of @p waiting to take next (NextWaitingIndex).
  template <typename T, typename RequestOf>
  static auto TakeNextLocked(std::vector<T>& waiting, RequestOf request_of) -> std::optional<T> {
    const auto index = NextWaitingIndex(waiting, request_of);
    if (index < 0) {
      return std::nullopt;
    }
    T taken = std::move(waiting[static_cast<std::size_t>(index)]);
    if (static_cast<std::size_t>(index) + 1 != waiting.size()) {
      waiting[static_cast<std::size_t>(index)] = std::move(waiting.back());
    }
    waiting.pop_back();
    return taken;
  }

  // Decoded sources from the start of their decode to the end of their render. The limit keeps
  // decode from running far ahead of the render executors and holding many sources in memory.
  std::mutex                                     decode_slot_mutex_;
  std::condition_variable                        decode_slot_cv_;
  std::size_t                                    decode_slots_in_use_ = 0;
  std::size_t                                    decode_slot_limit_   = 0;
  bool                                           stopping_            = false;

  // RenditionWorkCounts: the decodes and renders that the rendition stages ran.
  std::atomic<uint64_t>                          source_decodes_{0};
  std::atomic<uint64_t>                          pipeline_renders_{0};
  std::atomic<uint64_t>                          tier_scales_{0};
  std::atomic<uint64_t>                          master_renders_{0};

  std::mutex                                     cache_lock_;

  // ── Master renders (#1548); every member below is under cache_lock_ ──
  /// One photo that waits for a master render. @ref epoch is the value of master_epochs_ for
  /// the photo when it entered the queue.
  struct MasterJob {
    sl_element_id_t element_id = 0;
    image_id_t      image_id   = 0;
    uint64_t        epoch      = 0;
  };
  std::deque<MasterJob>                          master_queue_;
  /// The photos of master_queue_.
  std::unordered_set<sl_element_id_t>            master_queued_;
  /// Bumped for a photo by InvalidateThumbnail and the photo-wide CancelPending: a master render
  /// of an older value ends without pixels.
  std::unordered_map<sl_element_id_t, uint64_t>  master_epochs_;
  /// The last time a thumbnail request arrived or ended (pending_ changed).
  std::chrono::steady_clock::time_point          last_request_change_{};
  std::condition_variable                        master_cv_;
  bool                                           master_stopping_ = false;
  /// The job of the master render that runs now.
  std::optional<MasterJob>                       master_running_job_;
  /// True when the service has a disk cache; set before the scheduler starts.
  bool                                           master_enabled_ = false;
  /// The scheduler of the master renders; runs only with a disk cache.
  std::thread                                    master_thread_;

  /// One entry of the memory cache (#1549).
  struct CacheEntry {
    std::shared_ptr<ThumbnailGuard>        guard;
    /// Edit version of the pixels: the history label of the snapshot they show (#1547).
    std::string                            history_label;
    /// Size of the pixel buffer of the guard.
    std::size_t                            bytes = 0;
    /// Position in cache_lru_.
    std::list<ThumbnailCacheKey>::iterator lru;
  };
  // The memory cache, keyed by {element_id, resolution_tier}. cache_lru_ holds its keys with the
  // most recent use first; cache_bytes_ is the sum of the entry sizes. Under cache_lock_.
  std::list<ThumbnailCacheKey>                                        cache_lru_;
  std::unordered_map<ThumbnailCacheKey, CacheEntry>                   cache_{};
  std::size_t                                                         cache_bytes_ = 0;
  // The byte limit of the thumbnail pixels of the process (ThumbnailService::memory_budget).
  std::shared_ptr<ThumbnailMemoryBudget>                              memory_budget_;
  // MemoryCacheStats::requests and memory_hits.
  std::atomic<uint64_t>                                               requests_{0};
  std::atomic<uint64_t>                                               memory_hits_{0};
  std::unordered_map<ThumbnailCacheKey, std::vector<PendingCallback>> pending_{};

  // Generation tokens for Strategy A (pre-flight cancellation).
  // Tokens are keyed by {element, resolution} so cancelling an old zoom tier
  // does not invalidate the currently visible tier for the same element.
  std::unordered_map<ThumbnailCacheKey, std::shared_ptr<std::atomic<uint64_t>>>
      generation_tokens_{};
  // The priority of the waiting request of each key (RenditionRequest::priority). Under
  // cache_lock_.
  std::unordered_map<ThumbnailCacheKey, std::shared_ptr<std::atomic<std::uint8_t>>>
      priority_tokens_{};

  auto GetOrCreatePriorityTokenLocked(const ThumbnailCacheKey& key)
      -> std::shared_ptr<std::atomic<std::uint8_t>> {
    auto& token = priority_tokens_[key];
    if (!token) {
      token = std::make_shared<std::atomic<std::uint8_t>>(
          static_cast<std::uint8_t>(ThumbnailRequestPriority::kVisible));
    }
    return token;
  }

  State(std::shared_ptr<SleeveServiceImpl>   sleeve_service,
        std::shared_ptr<ImagePoolService>    image_pool_service,
        std::shared_ptr<PipelineMgmtService> pipeline_service,
        std::shared_ptr<Storage> storage_service, std::string project_uuid,
        std::filesystem::path thumbnail_cache_root, std::size_t batch_executor_count)
      : sleeve_service_(std::move(sleeve_service)),
        image_pool_service_(std::move(image_pool_service)),
        pipeline_service_(std::move(pipeline_service)),
        storage_(std::move(storage_service)),
        project_uuid_(std::move(project_uuid)),
        executors_(batch_executor_count,
                   pipeline_service_ ? pipeline_service_->GetAcceleratorBackendPreference()
                                     : AcceleratorBackendPreference::TestDefault,
                   pipeline_service_ ? pipeline_service_->LutResources() : nullptr,
                   pipeline_service_ ? pipeline_service_->MaskAssets() : nullptr),
        render_scheduler_(executors_.Size()),
        lookup_thread_pool_(kLookupWorkerCount),
        decode_thread_pool_(ThumbnailDecodeWorkerCount()),
        decode_slot_limit_(ThumbnailDecodeWorkerCount() + 2 * executors_.Size()),
        memory_budget_(std::make_shared<ThumbnailMemoryBudget>(DefaultThumbnailMemoryLimit())) {
    if (storage_ && !project_uuid_.empty()) {
      if (thumbnail_cache_root.empty()) {
        disk_cache_service_ = std::make_unique<ThumbnailDiskCacheService>();
      } else {
        disk_cache_service_ = std::make_unique<ThumbnailDiskCacheService>(thumbnail_cache_root);
      }
      disk_cache_service_->Initialize(project_uuid_);
    }
  }

  // ── Memory cache; every function below runs with cache_lock_ held ──

  /// The entry of @p key, now the entry of the most recent use; null when the cache has none.
  auto TouchCachedLocked(const ThumbnailCacheKey& key) -> CacheEntry* {
    const auto it = cache_.find(key);
    if (it == cache_.end()) {
      return nullptr;
    }
    cache_lru_.splice(cache_lru_.begin(), cache_lru_, it->second.lru);
    return &it->second;
  }

  /// Put @p guard as the entry of @p key (replacing an entry of the key), then trim.
  /// @p history_label is the edit version of its pixels.
  void InsertCachedLocked(const ThumbnailCacheKey& key, std::shared_ptr<ThumbnailGuard> guard,
                          std::string history_label) {
    EraseCachedLocked(key);
    const std::size_t bytes = PixelBytes(guard.get());
    cache_lru_.push_front(key);
    cache_.emplace(key, CacheEntry{.guard         = std::move(guard),
                                   .history_label = std::move(history_label),
                                   .bytes         = bytes,
                                   .lru           = cache_lru_.begin()});
    cache_bytes_ += bytes;
    TrimCacheLocked();
  }

  void EraseCachedLocked(const ThumbnailCacheKey& key) {
    const auto it = cache_.find(key);
    if (it == cache_.end()) {
      return;
    }
    cache_bytes_ -= it->second.bytes;
    cache_lru_.erase(it->second.lru);
    cache_.erase(it);
  }

  /// Remove unpinned entries of the least recent use while the cache and the other holders of
  /// the budget hold more than its limit. Pinned entries stay.
  void TrimCacheLocked() {
    const std::size_t limit = memory_budget_->LimitBytes();
    const auto        over  = [&] { return cache_bytes_ + memory_budget_->HeldBytes() > limit; };
    for (auto it = cache_lru_.end(); it != cache_lru_.begin() && over();) {
      --it;
      const auto entry_it = cache_.find(*it);
      if (entry_it == cache_.end()) {
        it = cache_lru_.erase(it);
        continue;
      }
      const auto& guard = entry_it->second.guard;
      if (guard && guard->pin_count_ > 0) {
        continue;
      }
      cache_bytes_ -= entry_it->second.bytes;
      cache_.erase(entry_it);
      it = cache_lru_.erase(it);
    }
  }

  /// Size of the pixel buffer of @p guard: its CPU pixels, or its GPU pixels without them.
  static auto PixelBytes(ThumbnailGuard* guard) -> std::size_t {
    if (guard == nullptr || !guard->thumbnail_buffer_) {
      return 0;
    }
    auto& buffer = *guard->thumbnail_buffer_;
    if (buffer.cpu_data_valid_) {
      const cv::Mat& pixels = buffer.GetCPUData();
      return pixels.total() * pixels.elemSize();
    }
    if (buffer.gpu_data_valid_) {
      return static_cast<std::size_t>(std::max(0, buffer.GetGPUWidth())) *
             static_cast<std::size_t>(std::max(0, buffer.GetGPUHeight())) *
             static_cast<std::size_t>(CV_ELEM_SIZE(buffer.GetGPUType()));
    }
    return 0;
  }

  // Get or create a generation token for the given request key.
  auto GetOrCreateGenerationToken(const ThumbnailCacheKey& key)
      -> std::shared_ptr<std::atomic<uint64_t>> {
    auto it = generation_tokens_.find(key);
    if (it != generation_tokens_.end() && it->second) {
      return it->second;
    }
    auto token              = std::make_shared<std::atomic<uint64_t>>(0);
    generation_tokens_[key] = token;
    return token;
  }

  void IncrementGenerationTokenLocked(const ThumbnailCacheKey& key) {
    auto token = GetOrCreateGenerationToken(key);
    token->fetch_add(1);
  }

  // ── Master renders (#1548); every function below runs with cache_lock_ held ──

  /// True when a tier of @p element_id has a memory cache entry with a pin.
  [[nodiscard]] auto ElementPinnedLocked(sl_element_id_t element_id) const -> bool {
    for (const auto tier : kAllThumbnailResolutions) {
      const auto it = cache_.find(ThumbnailCacheKey{element_id, tier});
      if (it != cache_.end() && it->second.guard && it->second.guard->pin_count_ > 0) {
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] auto MasterEpochLocked(sl_element_id_t element_id) const -> uint64_t {
    const auto it = master_epochs_.find(element_id);
    return it == master_epochs_.end() ? 0 : it->second;
  }

  /// The photo changed or left: its waiting master render goes, and a running one ends.
  void BumpMasterEpochLocked(sl_element_id_t element_id) {
    ++master_epochs_[element_id];
    if (master_queued_.erase(element_id) > 0) {
      std::erase_if(master_queue_,
                    [element_id](const MasterJob& job) { return job.element_id == element_id; });
    }
  }

  /// A thumbnail request arrived or ended (pending_ changed). The master renders wait until no
  /// request waits and kMasterRenderIdleDelay has passed since the last change.
  void NoteRequestChangeLocked() {
    last_request_change_ = std::chrono::steady_clock::now();
    if (pending_.empty()) {
      master_cv_.notify_one();
    }
  }

  /// A master render ended, with or without pixels: the next one can start.
  void FinishMasterRender() {
    std::unique_lock lock(cache_lock_);
    master_running_job_.reset();
    master_cv_.notify_one();
  }

  /**
   * @brief Queue a master render of the photo of @p request after its delivery (#1548).
   *
   * Only a thumbnail of a tier that the master serves queues one, and only when its pixels came
   * from @p source_tier smaller than the master: from a render or from a stored smaller entry.
   * A photo is in the queue at most once.
   */
  static void QueueMasterRender(const std::shared_ptr<State>& st, const RenditionRequest& request,
                                ThumbnailResolution source_tier);
  /// The scheduler thread: starts one master render at a time while no thumbnail request waits.
  void        RunMasterScheduler(const std::weak_ptr<State>& weak_self);
  /// Start the master render of @p job: lookup, decode, render, then the disk cache write.
  static void StartMasterRender(const std::shared_ptr<State>& st, const MasterJob& job);

  /// The disk cache key of the photo @p element_id at @p resolution with the edit version
  /// @p history_label (HistoryLabelText); nullopt without a disk cache.
  auto BuildDiskCacheKey(sl_element_id_t element_id, const std::string& history_label,
                         ThumbnailResolution resolution) const
      -> std::optional<ThumbnailDiskCacheKey> {
    if (!disk_cache_service_ || project_uuid_.empty()) {
      return std::nullopt;
    }
    ThumbnailDiskCacheKey key;
    key.project_uuid         = project_uuid_;
    key.element_id           = element_id;
    key.resolution           = resolution;
    key.purpose              = ThumbnailDiskCachePurpose::kThumbnail;
    key.edit_version_hash    = history_label;
    key.cache_schema_version = kDiskCacheSchemaVersion;
    return key;
  }

  /// Queue @p request on a lookup worker.
  static void StartRendition(const std::shared_ptr<State>&     st,
                             std::shared_ptr<RenditionRequest> request);
  /**
   * @brief Lookup stage of a batch of waiting requests (#1552, #1579).
   *
   * The history labels of the batch come from one storage query
   * (PipelineMgmtService::ListCommittedLabels), and each request with a label tries the stored
   * tiers (@ref ServeFromStoredTiers). The committed snapshots of the others come from one
   * storage read (PipelineMgmtService::AcquireCommittedSnapshots), then LookUpRendition for
   * each. A preview render has no stored tier and goes to the snapshot read directly.
   */
  static void LookUpRenditions(const std::shared_ptr<State>&                  st,
                               std::vector<std::shared_ptr<RenditionRequest>> batch);
  /**
   * @brief Serve @p request from what is stored for its edit version (the history label of
   *        @p request): the disk cache entry of its tier, then a larger tier scaled down. A
   *        master render ends here when the master of that edit version is stored.
   *
   * Needs no committed snapshot (#1579). @return True when the request ended: delivered,
   * canceled, or a master render with its master stored. False when it needs a render.
   */
  static auto ServeFromStoredTiers(const std::shared_ptr<State>&            st,
                                   const std::shared_ptr<RenditionRequest>& request) -> bool;
  /// Lookup stage of one request with its committed snapshot: a preview render, or the stored
  /// tiers when the snapshot has another edit version than the label read, then a render.
  static void LookUpRendition(const std::shared_ptr<State>&                st,
                              const std::shared_ptr<RenditionRequest>&     request,
                              std::shared_ptr<const PipelineGraphSnapshot> snapshot);

  /// Pixels of a stored larger tier scaled to the requested tier, with their encoding.
  struct ScaledTier {
    std::unique_ptr<ImageBuffer> pixels;
    ViewerDisplayConfig          encoding{};
    /// The stored tier that the pixels come from.
    ThumbnailResolution          source_tier = ThumbnailResolution::k1024;
  };
  /**
   * @brief The nearest larger tier of the photo of @p request with the edit version of
   *        @p request (its history label), scaled to the tier of @p request (#1547).
   *
   * Reads the memory cache first, then the disk cache, each from the nearest larger tier up. A
   * disk entry without its encoding does not serve. Runs on a lookup worker.
   * @return nullopt when no larger tier of that edit version is stored.
   */
  static auto ScaleFromLargerTier(const std::shared_ptr<State>& st, const RenditionRequest& request)
      -> std::optional<ScaledTier>;
  /// Decode stage on a decode worker: read the file and decode the RAW at the tier's resolution.
  static void DecodeRenditionSource(const std::shared_ptr<State>&                st,
                                    const std::shared_ptr<RenditionRequest>&     request,
                                    std::shared_ptr<const PipelineGraphSnapshot> snapshot,
                                    std::optional<ThumbnailDiskCacheKey>         disk_key);
  /// Decode of a job that a decode worker took with a decode slot (DecodeRenditionSource).
  static void DecodeTakenJob(const std::shared_ptr<State>& st, DecodeJob job,
                             std::shared_ptr<void> decode_slot);
  /// Render stage on a render worker and one batch executor of the pool.
  static void ScheduleRenditionRender(const std::shared_ptr<State>&                st,
                                      const std::shared_ptr<RenditionRequest>&     request,
                                      std::shared_ptr<const PipelineGraphSnapshot> snapshot,
                                      std::optional<ThumbnailDiskCacheKey>         disk_key,
                                      std::shared_ptr<const PreparedRawInput>      source,
                                      std::shared_ptr<void>                        decode_slot);

  /// Wait for a decode slot. Returns null when the service is stopping. The slot is free again
  /// when the last copy of the returned handle is destroyed.
  static auto AcquireDecodeSlot(const std::shared_ptr<State>& st) -> std::shared_ptr<void> {
    std::unique_lock lock(st->decode_slot_mutex_);
    st->decode_slot_cv_.wait(lock, [&st] {
      return st->stopping_ || st->decode_slots_in_use_ < st->decode_slot_limit_;
    });
    if (st->stopping_) {
      return nullptr;
    }
    ++st->decode_slots_in_use_;
    // Non-null so the handle tests true; the deleter only frees the slot.
    return std::shared_ptr<void>(st.get(), [st](void*) {
      {
        std::lock_guard release_lock(st->decode_slot_mutex_);
        --st->decode_slots_in_use_;
      }
      st->decode_slot_cv_.notify_one();
    });
  }

  /// Stop the worker pools while every member is still alive: queued work is dropped and running
  /// work finishes. Each queued task holds the State, so the owner calls this before it drops its
  /// reference; otherwise the last task would destroy the pools from their own thread.
  void        StopWorkers() {
    {
      std::lock_guard lock(cache_lock_);
      master_stopping_ = true;
    }
    master_cv_.notify_all();
    if (master_thread_.joinable()) {
      if (master_thread_.get_id() == std::this_thread::get_id()) {
        master_thread_.detach();
      } else {
        master_thread_.join();
      }
    }
    {
      std::lock_guard lock(decode_slot_mutex_);
      stopping_ = true;
    }
    decode_slot_cv_.notify_all();
    lookup_thread_pool_.Shutdown();
    decode_thread_pool_.Shutdown();
    render_scheduler_.Shutdown();
  }

  ~State() { StopWorkers(); }
};

void ThumbnailService::State::StartRendition(const std::shared_ptr<State>&     st,
                                             std::shared_ptr<RenditionRequest> request) {
  {
    std::lock_guard lock(st->stage_mutex_);
    request->sequence = ++st->stage_sequence_;
    st->lookup_waiting_.push_back(std::move(request));
  }
  // One task for each waiting request. A task takes the requests to run next, which need not be
  // the one queued here, up to kLookupBatchSize of them (#1552): their committed snapshots come
  // from one storage read. A task that finds no waiting request ends.
  st->lookup_thread_pool_.Submit([st] {
    std::vector<std::shared_ptr<RenditionRequest>> batch;
    {
      std::lock_guard lock(st->stage_mutex_);
      while (batch.size() < kLookupBatchSize) {
        auto taken = TakeNextLocked(st->lookup_waiting_,
                                    [](const auto& request) -> const RenditionRequest& {
                                      return *request;
                                    });
        if (!taken.has_value()) {
          break;
        }
        batch.push_back(std::move(*taken));
      }
    }
    LookUpRenditions(st, std::move(batch));
  });
}

void ThumbnailService::State::LookUpRenditions(
    const std::shared_ptr<State>& st, std::vector<std::shared_ptr<RenditionRequest>> batch) {
  // A canceled request ends here, without a storage read.
  std::erase_if(batch, [](const std::shared_ptr<RenditionRequest>& request) {
    if (request->IsCanceled()) {
      request->Fail(ThumbnailRequestStatus::kCanceled, "Request was canceled.");
      return true;
    }
    return false;
  });
  if (batch.empty()) {
    return;
  }

  // The stored tiers of each edit version: the labels of the batch in one query, no snapshot.
  std::vector<std::shared_ptr<RenditionRequest>> labeled;
  std::vector<std::shared_ptr<RenditionRequest>> unserved;
  for (auto& request : batch) {
    (request->build_document ? unserved : labeled).push_back(std::move(request));
  }
  if (!labeled.empty()) {
    std::vector<sl_element_id_t> label_ids;
    label_ids.reserve(labeled.size());
    for (const auto& request : labeled) {
      label_ids.push_back(request->element_id);
    }
    std::vector<std::optional<CommittedHistoryLabel>> labels;
    try {
      labels = st->pipeline_service_->ListCommittedLabels(label_ids);
    } catch (...) {
      // The snapshot read below reports the error of each photo.
      labels.assign(labeled.size(), std::nullopt);
    }
    for (std::size_t index = 0; index < labeled.size(); ++index) {
      auto& request = labeled[index];
      if (index < labels.size() && labels[index].has_value()) {
        request->history_label = HistoryLabelText(*labels[index]);
        try {
          if (ServeFromStoredTiers(st, request)) {
            continue;
          }
        } catch (const std::exception& e) {
          request->Fail(ThumbnailRequestStatus::kError, e.what());
          continue;
        } catch (...) {
          request->Fail(ThumbnailRequestStatus::kError,
                        "[ERROR] ThumbnailService: lookup failed with an unknown error.");
          continue;
        }
      }
      unserved.push_back(std::move(request));
    }
  }
  if (unserved.empty()) {
    return;
  }

  // The requests that need a render or a preview document: their snapshots in one storage read.
  std::vector<sl_element_id_t> ids;
  ids.reserve(unserved.size());
  for (const auto& request : unserved) {
    ids.push_back(request->element_id);
  }
  std::vector<CommittedSnapshotRead> snapshots;
  try {
    snapshots = st->pipeline_service_->AcquireCommittedSnapshots(ids);
  } catch (const std::exception& e) {
    snapshots.assign(unserved.size(), CommittedSnapshotRead{});
    for (auto& read : snapshots) {
      read.error = e.what();
    }
  }
  for (std::size_t index = 0; index < unserved.size(); ++index) {
    const auto& request = unserved[index];
    auto&       read    = snapshots[index];
    if (!read.snapshot) {
      request->Fail(ThumbnailRequestStatus::kError,
                    std::format("[ERROR] ThumbnailService: committed state of element {} is not "
                                "available: {}",
                                request->element_id, read.error));
      continue;
    }
    try {
      LookUpRendition(st, request, std::move(read.snapshot));
    } catch (const std::exception& e) {
      request->Fail(ThumbnailRequestStatus::kError, e.what());
    } catch (...) {
      request->Fail(ThumbnailRequestStatus::kError,
                    "[ERROR] ThumbnailService: lookup failed with an unknown error.");
    }
  }
}

void ThumbnailService::State::LookUpRendition(const std::shared_ptr<State>&                st,
                                              const std::shared_ptr<RenditionRequest>&     request,
                                              std::shared_ptr<const PipelineGraphSnapshot> snapshot) {

  if (request->build_document) {
    // A preview render: the caller document of the photo, with no disk cache read or write.
    ThumbnailPreviewDocument preview;
    try {
      preview = request->build_document(snapshot);
    } catch (const std::exception& e) {
      request->Fail(ThumbnailRequestStatus::kError, e.what());
      return;
    }
    if (!preview.snapshot) {
      request->Fail(ThumbnailRequestStatus::kError,
                    std::format("[ERROR] ThumbnailService: the preview of element {} has no "
                                "document.",
                                request->element_id));
      return;
    }
    request->output_color = std::move(preview.output_color);
    DecodeRenditionSource(st, request, std::move(preview.snapshot), std::nullopt);
    return;
  }

  // The stored tiers were read for the label of the query. A commit between that query and the
  // snapshot read gives the snapshot another edit version, with its own stored tiers.
  auto history_label = HistoryLabelTextOf(*snapshot);
  if (history_label != request->history_label) {
    request->history_label = std::move(history_label);
    if (ServeFromStoredTiers(st, request)) {
      return;
    }
  }
  auto disk_key = st->BuildDiskCacheKey(request->element_id, request->history_label,
                                        request->resolution);
  DecodeRenditionSource(st, request, std::move(snapshot), std::move(disk_key));
}

auto ThumbnailService::State::ServeFromStoredTiers(const std::shared_ptr<State>&            st,
                                                   const std::shared_ptr<RenditionRequest>& request)
    -> bool {
  if (request->IsCanceled()) {
    request->Fail(ThumbnailRequestStatus::kCanceled, "Request was canceled.");
    return true;
  }
  const auto disk_key =
      st->BuildDiskCacheKey(request->element_id, request->history_label, request->resolution);
  if (request->master_render) {
    // The master of this edit version may be stored since the photo entered the queue.
    if (!disk_key.has_value() || st->disk_cache_service_->Contains(*disk_key)) {
      request->Fail(ThumbnailRequestStatus::kCanceled,
                    "The master of this edit version is stored.");
      return true;
    }
    return false;
  }
  if (disk_key.has_value()) {
    auto entry = st->disk_cache_service_->ReadEntry(*disk_key);
    if (request->IsCanceled()) {
      request->Fail(ThumbnailRequestStatus::kCanceled, "Request was canceled.");
      return true;
    }
    // An entry without its encoding does not serve: the pixels cannot be shown without it.
    if (entry.has_value() && entry->encoding.has_value() && entry->pixels &&
        entry->pixels->cpu_data_valid_) {
      if (auto display = MakeDisplayCacheThumbnailBuffer(*entry->pixels)) {
        // The codec stores the code values without a color change, so the pixels keep the
        // encoding that the render gave them.
        if (request->DeliverPixels(std::move(display), *entry->encoding)) {
          QueueMasterRender(st, *request, request->resolution);
        }
        return true;
      }
    }
  }

  // A miss of the tier: a stored larger tier of this edit version, scaled down, takes the place
  // of a decode and a render. The scaled pixels go to the memory cache only.
  if (auto scaled = ScaleFromLargerTier(st, *request)) {
    if (request->IsCanceled()) {
      request->Fail(ThumbnailRequestStatus::kCanceled, "Request was canceled.");
      return true;
    }
    st->tier_scales_.fetch_add(1, std::memory_order_relaxed);
    if (request->DeliverPixels(std::move(scaled->pixels), scaled->encoding)) {
      QueueMasterRender(st, *request, scaled->source_tier);
    }
    return true;
  }
  return false;
}

auto ThumbnailService::State::ScaleFromLargerTier(const std::shared_ptr<State>& st,
                                                  const RenditionRequest&       request)
    -> std::optional<ScaledTier> {
  if (request.history_label.empty()) {
    return std::nullopt;
  }
  // kAllThumbnailResolutions goes from the smallest tier up, so the nearest larger tier is first.
  std::vector<ThumbnailResolution> larger_tiers;
  for (const auto tier : kAllThumbnailResolutions) {
    if (ResolutionToMaxEdge(tier) > ResolutionToMaxEdge(request.resolution)) {
      larger_tiers.push_back(tier);
    }
  }

  // The memory cache: the pixels are ready. An entry of another edit version does not serve.
  for (const auto tier : larger_tiers) {
    std::shared_ptr<ThumbnailGuard> source;
    {
      std::unique_lock lock(st->cache_lock_);
      const auto       it = st->cache_.find(ThumbnailCacheKey{request.element_id, tier});
      if (it != st->cache_.end() && it->second.history_label == request.history_label &&
          it->second.guard && it->second.guard->thumbnail_buffer_ &&
          it->second.guard->thumbnail_buffer_->cpu_data_valid_) {
        source = it->second.guard;
      }
    }
    if (!source) {
      continue;
    }
    // The pixels of a cache entry do not change after its insertion, and the guard keeps them
    // alive while the entry leaves the cache.
    if (auto pixels =
            ScaleDisplayPixelsToTier(source->thumbnail_buffer_->GetCPUData(), request.resolution)) {
      return ScaledTier{
          .pixels = std::move(pixels), .encoding = source->encoding, .source_tier = tier};
    }
  }

  // The disk cache: an entry of a larger tier was rendered from the history that its key names,
  // and it stores the encoding of its pixels.
  for (const auto tier : larger_tiers) {
    if (request.IsCanceled()) {
      return std::nullopt;
    }
    const auto disk_key = st->BuildDiskCacheKey(request.element_id, request.history_label, tier);
    if (!disk_key.has_value()) {
      break;
    }
    auto entry = st->disk_cache_service_->ReadEntry(*disk_key);
    if (!entry.has_value() || !entry->encoding.has_value() || !entry->pixels ||
        !entry->pixels->cpu_data_valid_) {
      continue;
    }
    const auto display = MakeDisplayCacheThumbnailBuffer(*entry->pixels);
    if (!display) {
      continue;
    }
    if (auto pixels = ScaleDisplayPixelsToTier(display->GetCPUData(), request.resolution)) {
      return ScaledTier{
          .pixels = std::move(pixels), .encoding = *entry->encoding, .source_tier = tier};
    }
  }
  return std::nullopt;
}

void ThumbnailService::State::DecodeRenditionSource(
    const std::shared_ptr<State>& st, const std::shared_ptr<RenditionRequest>& request,
    std::shared_ptr<const PipelineGraphSnapshot> snapshot,
    std::optional<ThumbnailDiskCacheKey>         disk_key) {
  {
    std::lock_guard lock(st->stage_mutex_);
    st->decode_waiting_.push_back(DecodeJob{
        .request = request, .snapshot = std::move(snapshot), .disk_key = std::move(disk_key)});
  }
  // One task for each waiting job. The task takes the job to run next when it holds a decode
  // slot, so a job of a higher priority that arrives while the slots are taken runs first
  // (#1552). A canceled job ends without a decode, and the task takes the next one.
  st->decode_thread_pool_.Submit([st] {
    const auto request_of = [](const DecodeJob& job) -> const RenditionRequest& {
      return *job.request;
    };
    auto decode_slot = AcquireDecodeSlot(st);
    if (!decode_slot) {
      std::optional<DecodeJob> job;
      {
        std::lock_guard lock(st->stage_mutex_);
        job = TakeNextLocked(st->decode_waiting_, request_of);
      }
      if (job.has_value()) {
        job->request->Fail(ThumbnailRequestStatus::kCanceled, "Thumbnail service is stopping.");
      }
      return;
    }
    while (true) {
      std::optional<DecodeJob> job;
      {
        std::lock_guard lock(st->stage_mutex_);
        job = TakeNextLocked(st->decode_waiting_, request_of);
      }
      if (!job.has_value()) {
        return;
      }
      if (job->request->IsCanceled()) {
        job->request->Fail(ThumbnailRequestStatus::kCanceled, "Request was canceled.");
        continue;
      }
      DecodeTakenJob(st, std::move(*job), std::move(decode_slot));
      return;
    }
  });
}

void ThumbnailService::State::DecodeTakenJob(const std::shared_ptr<State>& st, DecodeJob job,
                                             std::shared_ptr<void> decode_slot) {
  const auto& request = job.request;
  try {
    {
      auto image = st->image_pool_service_->Read<std::shared_ptr<Image>>(
          request->image_id, [](const std::shared_ptr<Image>& img) { return img; });
      if (!image) {
        throw std::runtime_error(
            std::format("[ERROR] ThumbnailService: image {} of element {} is not in the pool.",
                        request->image_id, request->element_id));
      }
      std::shared_ptr<const PreparedRawInput> source;
      {
        const auto encoded = ByteBufferLoader::LoadByteBufferFromImage(std::move(image));
        if (request->IsCanceled()) {
          request->Fail(ThumbnailRequestStatus::kCanceled, "Request was canceled.");
          return;
        }
        // RAW content goes to the RAW decoder and raster content to the raster decoder, which
        // uses the scaled JPEG decode at reduced resolutions.
        source = std::make_shared<const PreparedRawInput>(
            LoadEncodedImage(std::as_bytes(std::span<const uint8_t>(encoded)),
                             ResolutionToDecodeRes(request->resolution)));
        st->source_decodes_.fetch_add(1, std::memory_order_relaxed);
      }
      ScheduleRenditionRender(st, request, std::move(job.snapshot), std::move(job.disk_key),
                              std::move(source), std::move(decode_slot));
    }
  } catch (const std::exception& e) {
    request->FailCanceledOr(e.what());
  } catch (...) {
    request->FailCanceledOr("[ERROR] ThumbnailService: decode failed with an unknown error.");
  }
}

void ThumbnailService::State::ScheduleRenditionRender(
    const std::shared_ptr<State>& st, const std::shared_ptr<RenditionRequest>& request,
    std::shared_ptr<const PipelineGraphSnapshot> snapshot,
    std::optional<ThumbnailDiskCacheKey> disk_key, std::shared_ptr<const PreparedRawInput> source,
    std::shared_ptr<void> decode_slot) {
  // The executor a render takes from the pool, returned when the task completes.
  struct ExecutorLease {
    std::optional<std::size_t> index;
  };
  auto         lease = std::make_shared<ExecutorLease>();

  PipelineTask task;
  task.options_.render_desc_.render_type_ = RenderType::THUMBNAIL;
  task.options_.render_desc_.max_edge_    = ResolutionToMaxEdge(request->resolution);
  task.options_.render_desc_.decode_res_  = ResolutionToDecodeRes(request->resolution);
  task.options_.is_blocking_              = false;
  task.options_.is_callback_              = true;
  task.options_.is_seq_callback_          = false;
  task.cancel_requested_                  = [request] { return request->IsCanceled(); };
  task.options_.export_output_color_      = request->output_color;
  const ViewerDisplayConfig encoding      = RenditionEncodingOf(*snapshot, request->output_color);
  task.snapshot_                          = std::move(snapshot);
  task.prepared_input_                    = std::move(source);

  task.prepare_                           = [st, lease](PipelineTask& prepared) -> bool {
    auto [index, executor]      = st->executors_.Take();
    lease->index                = index;
    prepared.pipeline_executor_ = std::move(executor);
    return true;
  };

  task.callback_ = [st, request, disk_key, encoding](ImageBuffer& result) {
    st->pipeline_renders_.fetch_add(1, std::memory_order_relaxed);
    if (request->IsCanceled()) {
      return;
    }
    auto display = MakeDisplayCacheThumbnailBuffer(result);
    if (!display) {
      return;
    }
    const auto guard = request->DeliverPixels(std::move(display), encoding);
    if (guard && guard->thumbnail_buffer_ && disk_key.has_value()) {
      try {
        std::shared_ptr<ImageBuffer> pixels(guard, guard->thumbnail_buffer_.get());
        st->disk_cache_service_->EnqueueWrite(*disk_key, std::move(pixels),
                                              ThumbnailCacheFormat::kJpeg, encoding);
      } catch (...) {
        // The disk cache only speeds up later requests; the pixels were already delivered.
      }
    }
    if (guard) {
      QueueMasterRender(st, *request, request->resolution);
    }
  };

  // Runs once on every terminal path, after the render released the executor's lock. A request
  // that delivered pixels ignores the failure below.
  // The decode slot is free once the render ends and the task drops this handler.
  task.on_complete_ = [st, request, lease, decode_slot = std::move(decode_slot)](
                          bool success, std::string message) {
    if (lease->index.has_value()) {
      st->executors_.Return(*lease->index);
    }
    request->FailCanceledOr(
        success || message.empty()
            ? std::format("[ERROR] ThumbnailService: render of element {} produced no thumbnail "
                          "buffer.",
                          request->element_id)
            : std::move(message));
  };

  try {
    st->render_scheduler_.ScheduleTask(std::move(task));
  } catch (const std::exception& e) {
    request->Fail(ThumbnailRequestStatus::kError,
                  std::format("[ERROR] ThumbnailService: failed to schedule element {}: {}",
                              request->element_id, e.what()));
  }
}

void ThumbnailService::State::QueueMasterRender(const std::shared_ptr<State>& st,
                                                const RenditionRequest&       request,
                                                ThumbnailResolution           source_tier) {
  if (request.master_render || request.build_document ||
      !IsServedFromThumbnailMaster(request.resolution) ||
      ResolutionToMaxEdge(source_tier) >= ResolutionToMaxEdge(kThumbnailMasterResolution)) {
    return;
  }
  if (!st->disk_cache_service_ || !st->disk_cache_service_->IsEnabled()) {
    return;
  }
  std::unique_lock lock(st->cache_lock_);
  if (!st->master_enabled_ || st->master_stopping_ ||
      st->master_queued_.contains(request.element_id)) {
    return;
  }
  const uint64_t epoch = st->MasterEpochLocked(request.element_id);
  if (st->master_running_job_.has_value() &&
      st->master_running_job_->element_id == request.element_id &&
      st->master_running_job_->epoch == epoch) {
    return;
  }
  st->master_queue_.push_back(
      MasterJob{.element_id = request.element_id, .image_id = request.image_id, .epoch = epoch});
  st->master_queued_.insert(request.element_id);
  st->master_cv_.notify_one();
}

void ThumbnailService::State::RunMasterScheduler(const std::weak_ptr<State>& weak_self) {
  std::unique_lock lock(cache_lock_);
  while (!master_stopping_) {
    if (master_running_job_.has_value() || master_queue_.empty() || !pending_.empty()) {
      master_cv_.wait(lock);
      continue;
    }
    const auto start_at = last_request_change_ + ThumbnailService::kMasterRenderIdleDelay;
    if (std::chrono::steady_clock::now() < start_at) {
      master_cv_.wait_until(lock, start_at);
      continue;
    }
    const MasterJob job = master_queue_.front();
    master_queue_.pop_front();
    master_queued_.erase(job.element_id);
    // A photo that left the view (no pin on any tier) gets its master with a later delivery.
    if (job.epoch != MasterEpochLocked(job.element_id) || !ElementPinnedLocked(job.element_id)) {
      continue;
    }
    master_running_job_ = job;
    lock.unlock();
    bool started = false;
    if (auto st = weak_self.lock()) {
      try {
        StartMasterRender(st, job);
        started = true;
      } catch (...) {
      }
    }
    lock.lock();
    if (!started) {
      master_running_job_.reset();
    }
  }
}

void ThumbnailService::State::StartMasterRender(const std::shared_ptr<State>& st,
                                                const MasterJob&              job) {
  auto request           = std::make_shared<RenditionRequest>();
  request->element_id    = job.element_id;
  request->image_id      = job.image_id;
  request->resolution    = kThumbnailMasterResolution;
  request->master_render = true;
  request->priority      = std::make_shared<std::atomic<std::uint8_t>>(
      static_cast<std::uint8_t>(ThumbnailRequestPriority::kMaster));
  request->canceled      = [st, job] {
    std::unique_lock lock(st->cache_lock_);
    return st->master_stopping_ || job.epoch != st->MasterEpochLocked(job.element_id) ||
           !st->ElementPinnedLocked(job.element_id);
  };
  // The guard goes to the disk cache write of the render stage only; the memory cache does not
  // change.
  request->on_pixels = [st](std::unique_ptr<ImageBuffer> pixels,
                            const ViewerDisplayConfig&   encoding,
                            const std::string& /*history_label*/) -> std::shared_ptr<ThumbnailGuard> {
    auto guard               = std::make_shared<ThumbnailGuard>();
    guard->thumbnail_buffer_ = std::move(pixels);
    guard->encoding          = encoding;
    st->master_renders_.fetch_add(1, std::memory_order_relaxed);
    st->FinishMasterRender();
    return guard;
  };
  request->on_failure = [st](ThumbnailRequestStatus /*status*/, std::string /*message*/) {
    st->FinishMasterRender();
  };
  StartRendition(st, std::move(request));
}

ThumbnailService::ThumbnailService(std::shared_ptr<SleeveServiceImpl>   sleeve_service,
                                   std::shared_ptr<ImagePoolService>    image_pool_service,
                                   std::shared_ptr<PipelineMgmtService> pipeline_service,
                                   std::shared_ptr<Storage>             storage_service,
                                   const std::string&                   project_uuid,
                                   const std::filesystem::path&         thumbnail_cache_root,
                                   std::size_t                          batch_executor_count)
    : state_(std::make_shared<State>(std::move(sleeve_service), std::move(image_pool_service),
                                     std::move(pipeline_service), std::move(storage_service),
                                     project_uuid, thumbnail_cache_root, batch_executor_count)) {
  // A growth of the bytes of another holder trims the cache. The handler holds no reference
  // to the state: the budget can outlive the service in the image store of the Library.
  std::weak_ptr<State> weak_state = state_;
  state_->memory_budget_->SetTrimHandler([weak_state] {
    if (auto st = weak_state.lock()) {
      std::unique_lock lock(st->cache_lock_);
      st->TrimCacheLocked();
    }
  });
  // Master renders exist only for the disk cache. The destructor stops the scheduler before it
  // drops the state, so the scheduler's lock of the weak state never ends the state.
  if (state_->disk_cache_service_) {
    state_->master_enabled_ = true;
    state_->master_thread_  = std::thread(
        [raw = state_.get(), weak_state] { raw->RunMasterScheduler(weak_state); });
  }
}

ThumbnailService::~ThumbnailService() {
  if (state_) {
    state_->memory_budget_->SetTrimHandler(nullptr);
    state_->StopWorkers();
  }
}

void ThumbnailService::GetThumbnail(sl_element_id_t id, image_id_t image_id,
                                    ThumbnailCallback callback, bool pin_if_found,
                                    CallbackDispatcher dispatcher, ThumbnailResolution resolution) {
  GetThumbnailDetailed(
      id, image_id,
      [callback = std::move(callback)](ThumbnailRequestResult result) {
        if (callback) {
          callback(std::move(result.guard));
        }
      },
      pin_if_found, std::move(dispatcher), resolution);
}

void ThumbnailService::GetThumbnailDetailed(sl_element_id_t id, image_id_t image_id,
                                            ThumbnailResultCallback callback, bool pin_if_found,
                                            CallbackDispatcher       dispatcher,
                                            ThumbnailResolution      resolution,
                                            ThumbnailRequestPriority priority) {
  auto st = state_;
  if (!st || !st->image_pool_service_ || !st->pipeline_service_) {
    throw std::runtime_error("[ERROR] ThumbnailService: Services not initialized.");
  }

  const ThumbnailCacheKey         cache_key{id, resolution};

  st->requests_.fetch_add(1, std::memory_order_relaxed);
  std::shared_ptr<ThumbnailGuard> guard;
  {
    std::unique_lock lock(st->cache_lock_);
    if (auto* entry = st->TouchCachedLocked(cache_key); entry != nullptr && entry->guard) {
      guard = entry->guard;
      if (pin_if_found) {
        guard->pin_count_++;
      }
      st->memory_hits_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  if (guard) {
    DispatchThumbnailResultCallback(callback, dispatcher,
                                    ThumbnailRequestResult{.guard  = guard,
                                                           .status = ThumbnailRequestStatus::kReady,
                                                           .message = {},
                                                           .key     = cache_key});
    return;
  }

  std::shared_ptr<std::atomic<uint64_t>>     gen_token;
  uint64_t                                   expected_gen = 0;
  std::shared_ptr<std::atomic<std::uint8_t>> priority_token;
  const auto                                 priority_value = static_cast<std::uint8_t>(priority);
  {
    std::unique_lock       lock(st->cache_lock_);
    State::PendingCallback pending_cb{};
    pending_cb.callback_   = std::move(callback);
    pending_cb.dispatcher_ = std::move(dispatcher);
    pending_cb.key_        = cache_key;
    st->NoteRequestChangeLocked();
    priority_token = st->GetOrCreatePriorityTokenLocked(cache_key);
    auto it        = st->pending_.find(cache_key);
    if (it != st->pending_.end()) {
      it->second.push_back(std::move(pending_cb));
      // The waiting request serves this caller too: it waits with the higher priority.
      if (priority_token->load() < priority_value) {
        priority_token->store(priority_value);
      }
      return;
    }
    std::vector<State::PendingCallback> pending_callbacks;
    pending_callbacks.push_back(std::move(pending_cb));
    st->pending_.emplace(cache_key, std::move(pending_callbacks));
    priority_token->store(priority_value);

    gen_token    = st->GetOrCreateGenerationToken(cache_key);
    expected_gen = gen_token->load();
  }

  // A changed generation means CancelPending or InvalidateThumbnail already answered or dropped
  // this request's callbacks, and a later request for the same key may be waiting.
  const auto generation_changed = [gen_token, expected_gen] {
    return gen_token->load() != expected_gen;
  };

  auto request        = std::make_shared<RenditionRequest>();
  request->element_id = id;
  request->image_id   = image_id;
  request->resolution = resolution;
  request->canceled   = generation_changed;
  request->priority   = std::move(priority_token);

  request->on_pixels  = [st, cache_key, generation_changed](
                           std::unique_ptr<ImageBuffer> pixels, const ViewerDisplayConfig& encoding,
                           const std::string& history_label) -> std::shared_ptr<ThumbnailGuard> {
    std::shared_ptr<ThumbnailGuard>     published;
    std::vector<State::PendingCallback> callbacks;
    {
      std::unique_lock lock(st->cache_lock_);
      if (generation_changed()) {
        return nullptr;
      }
      auto pending_it = st->pending_.find(cache_key);
      if (pending_it == st->pending_.end()) {
        return nullptr;
      }
      callbacks = std::move(pending_it->second);
      st->pending_.erase(pending_it);
      st->NoteRequestChangeLocked();

      published                    = std::make_shared<ThumbnailGuard>();
      published->thumbnail_buffer_ = std::move(pixels);
      published->encoding          = encoding;
      published->pin_count_        = static_cast<int>(std::max<size_t>(1, callbacks.size()));
      st->InsertCachedLocked(cache_key, published, history_label);
    }
    for (const auto& pending_cb : callbacks) {
      DispatchThumbnailResultCallback(
          pending_cb.callback_, pending_cb.dispatcher_,
          ThumbnailRequestResult{.guard   = published,
                                 .status  = ThumbnailRequestStatus::kReady,
                                 .message = {},
                                 .key     = cache_key});
    }
    return published;
  };

  request->on_failure = [st, cache_key, generation_changed](ThumbnailRequestStatus status,
                                                            std::string            message) {
    std::vector<State::PendingCallback> callbacks;
    {
      std::unique_lock lock(st->cache_lock_);
      if (generation_changed()) {
        return;
      }
      auto it = st->pending_.find(cache_key);
      if (it != st->pending_.end()) {
        callbacks = std::move(it->second);
        st->pending_.erase(it);
        st->NoteRequestChangeLocked();
      }
    }
    for (const auto& pending_cb : callbacks) {
      DispatchThumbnailResultCallback(
          pending_cb.callback_, pending_cb.dispatcher_,
          ThumbnailRequestResult{
              .guard = nullptr, .status = status, .message = message, .key = cache_key});
    }
  };

  State::StartRendition(st, std::move(request));
}

void ThumbnailService::RenderPreview(ThumbnailPreviewRequest request) {
  auto st = state_;
  if (!st || !st->image_pool_service_ || !st->pipeline_service_) {
    throw std::runtime_error("[ERROR] ThumbnailService: Services not initialized.");
  }
  if (!request.build_document || !request.on_complete) {
    throw std::invalid_argument(
        "[ERROR] ThumbnailService: a preview render needs a document builder and a completion.");
  }

  auto rendition            = std::make_shared<RenditionRequest>();
  rendition->element_id     = request.element_id;
  rendition->image_id       = request.image_id;
  rendition->resolution     = request.resolution;
  rendition->build_document = std::move(request.build_document);
  auto on_complete =
      std::make_shared<std::function<void(ThumbnailPreviewResult)>>(std::move(request.on_complete));
  // The pixels go to the caller only: no guard is returned, so nothing enters the memory cache,
  // and the request has no disk cache key.
  rendition->on_pixels =
      [on_complete](std::unique_ptr<ImageBuffer> pixels, const ViewerDisplayConfig& encoding,
                    const std::string& /*history_label*/) -> std::shared_ptr<ThumbnailGuard> {
    ThumbnailPreviewResult result;
    result.status   = ThumbnailRequestStatus::kReady;
    result.pixels   = std::shared_ptr<ImageBuffer>(std::move(pixels));
    result.encoding = encoding;
    try {
      (*on_complete)(std::move(result));
    } catch (...) {
    }
    return nullptr;
  };
  rendition->on_failure = [on_complete](ThumbnailRequestStatus status, std::string message) {
    ThumbnailPreviewResult result;
    result.status  = status;
    result.message = std::move(message);
    try {
      (*on_complete)(std::move(result));
    } catch (...) {
    }
  };
  State::StartRendition(st, std::move(rendition));
}

void ThumbnailService::SetRequestPriority(const ThumbnailCacheKey& key,
                                          ThumbnailRequestPriority priority) {
  auto st = state_;
  if (!st) {
    return;
  }
  std::unique_lock lock(st->cache_lock_);
  if (!st->pending_.contains(key)) {
    return;
  }
  st->GetOrCreatePriorityTokenLocked(key)->store(static_cast<std::uint8_t>(priority));
}

void ThumbnailService::CancelPending(const ThumbnailCacheKey& key) {
  auto st = state_;
  if (!st) {
    return;
  }

  std::vector<State::PendingCallback> callbacks_to_dispatch;
  {
    std::unique_lock lock(st->cache_lock_);

    // Increment the generation token so queued/in-flight work for this key
    // sees the mismatch and skips publishing stale results.
    st->IncrementGenerationTokenLocked(key);

    auto it = st->pending_.find(key);
    if (it != st->pending_.end()) {
      callbacks_to_dispatch = std::move(it->second);
      st->pending_.erase(it);
      st->NoteRequestChangeLocked();
    }
  }

  for (const auto& cb : callbacks_to_dispatch) {
    DispatchThumbnailResultCallback(
        cb.callback_, cb.dispatcher_,
        ThumbnailRequestResult{.guard   = nullptr,
                               .status  = ThumbnailRequestStatus::kCanceled,
                               .message = "Thumbnail request was canceled.",
                               .key     = key});
  }
}

void ThumbnailService::CancelPending(sl_element_id_t sleeve_element_id) {
  auto st = state_;
  if (!st) {
    return;
  }

  std::vector<State::PendingCallback> callbacks_to_dispatch;
  {
    std::unique_lock lock(st->cache_lock_);

    for (auto res : kAllThumbnailResolutions) {
      ThumbnailCacheKey key{sleeve_element_id, res};
      st->IncrementGenerationTokenLocked(key);
      auto it = st->pending_.find(key);
      if (it == st->pending_.end()) {
        continue;
      }
      auto callbacks = std::move(it->second);
      st->pending_.erase(it);
      callbacks_to_dispatch.insert(callbacks_to_dispatch.end(),
                                   std::make_move_iterator(callbacks.begin()),
                                   std::make_move_iterator(callbacks.end()));
    }
    st->BumpMasterEpochLocked(sleeve_element_id);
    st->NoteRequestChangeLocked();
  }

  for (const auto& cb : callbacks_to_dispatch) {
    DispatchThumbnailResultCallback(
        cb.callback_, cb.dispatcher_,
        ThumbnailRequestResult{.guard   = nullptr,
                               .status  = ThumbnailRequestStatus::kCanceled,
                               .message = "Thumbnail request was canceled.",
                               .key     = cb.key_});
  }
}

void ThumbnailService::ReleaseThumbnail(const ThumbnailCacheKey& key) {
  auto st = state_;
  if (!st) {
    return;
  }

  CancelPending(key);

  std::unique_lock lock(st->cache_lock_);
  const auto       it = st->cache_.find(key);
  if (it == st->cache_.end() || !it->second.guard) {
    return;
  }
  auto& guard = it->second.guard;
  if (guard->pin_count_ > 0) {
    guard->pin_count_--;
  }
  // The entry stays without pins; the byte limit removes it when the cache needs the room.
  if (guard->pin_count_ == 0) {
    st->TrimCacheLocked();
  }
}

void ThumbnailService::ReleaseThumbnail(sl_element_id_t sleeve_element_id) {
  for (auto res : kAllThumbnailResolutions) {
    ReleaseThumbnail(ThumbnailCacheKey{sleeve_element_id, res});
  }
}

void ThumbnailService::InvalidateThumbnail(sl_element_id_t sleeve_element_id) {
  auto st = state_;
  if (!st) {
    return;
  }

  std::vector<State::PendingCallback> callbacks_to_dispatch;
  {
    std::unique_lock lock(st->cache_lock_);

    // Invalidate all resolution tiers for this element. The changed generation stops the
    // running requests, so their waiting callers get a canceled answer here.
    for (auto res : kAllThumbnailResolutions) {
      ThumbnailCacheKey key{sleeve_element_id, res};
      st->IncrementGenerationTokenLocked(key);
      if (auto it = st->pending_.find(key); it != st->pending_.end()) {
        callbacks_to_dispatch.insert(callbacks_to_dispatch.end(),
                                     std::make_move_iterator(it->second.begin()),
                                     std::make_move_iterator(it->second.end()));
        st->pending_.erase(it);
      }
      st->EraseCachedLocked(key);
    }
    st->BumpMasterEpochLocked(sleeve_element_id);
    st->NoteRequestChangeLocked();
  }

  for (const auto& cb : callbacks_to_dispatch) {
    DispatchThumbnailResultCallback(
        cb.callback_, cb.dispatcher_,
        ThumbnailRequestResult{.guard   = nullptr,
                               .status  = ThumbnailRequestStatus::kCanceled,
                               .message = "Thumbnail request was canceled.",
                               .key     = cb.key_});
  }

  if (st->disk_cache_service_ && !st->project_uuid_.empty()) {
    st->disk_cache_service_->Invalidate(st->project_uuid_, sleeve_element_id);
  }
}

auto ThumbnailService::memory_budget() const -> std::shared_ptr<ThumbnailMemoryBudget> {
  return state_ ? state_->memory_budget_ : nullptr;
}

auto ThumbnailService::GetMemoryCacheStats() const -> MemoryCacheStats {
  auto st = state_;
  if (!st) {
    return {};
  }
  MemoryCacheStats stats;
  stats.limit_bytes = st->memory_budget_->LimitBytes();
  stats.held_bytes  = st->memory_budget_->HeldBytes();
  stats.requests    = st->requests_.load(std::memory_order_relaxed);
  stats.memory_hits = st->memory_hits_.load(std::memory_order_relaxed);
  std::unique_lock lock(st->cache_lock_);
  stats.cache_bytes = st->cache_bytes_;
  stats.entries     = st->cache_.size();
  for (const auto& [key, entry] : st->cache_) {
    if (entry.guard && entry.guard->pin_count_ > 0) {
      ++stats.pinned_entries;
    }
  }
  return stats;
}

// ── Phase 4: Disk cache configuration & operations ────────────────────────

void ThumbnailService::SetDiskCacheEnabled(bool enabled) {
  if (state_ && state_->disk_cache_service_) {
    state_->disk_cache_service_->SetEnabled(enabled);
  }
}

bool ThumbnailService::IsDiskCacheEnabled() const {
  if (state_ && state_->disk_cache_service_) {
    return state_->disk_cache_service_->IsEnabled();
  }
  return false;
}

void ThumbnailService::SetDiskCacheRoot(const std::filesystem::path& cache_root) {
  if (state_ && state_->disk_cache_service_) {
    state_->disk_cache_service_->SetCacheRoot(cache_root);
  }
}

std::filesystem::path ThumbnailService::GetDiskCacheRoot() const {
  if (state_ && state_->disk_cache_service_) {
    return state_->disk_cache_service_->GetCacheRoot();
  }
  return {};
}

void ThumbnailService::SetDiskCacheMaxEntries(size_t max_entries) {
  if (state_ && state_->disk_cache_service_) {
    state_->disk_cache_service_->SetMaxEntries(max_entries);
  }
}

size_t ThumbnailService::GetDiskCacheMaxEntries() const {
  if (state_ && state_->disk_cache_service_) {
    return state_->disk_cache_service_->GetMaxEntries();
  }
  return 0;
}

void ThumbnailService::SetDiskCacheJpegQuality(int quality) {
  if (state_ && state_->disk_cache_service_) {
    state_->disk_cache_service_->SetJpegQuality(quality);
  }
}

int ThumbnailService::GetDiskCacheJpegQuality() const {
  if (state_ && state_->disk_cache_service_) {
    return state_->disk_cache_service_->GetJpegQuality();
  }
  return 85;
}

void ThumbnailService::SetDiskCacheWebPQuality(int quality) {
  if (state_ && state_->disk_cache_service_) {
    state_->disk_cache_service_->SetWebPQuality(quality);
  }
}

int ThumbnailService::GetDiskCacheWebPQuality() const {
  if (state_ && state_->disk_cache_service_) {
    return state_->disk_cache_service_->GetWebPQuality();
  }
  return 80;
}

void ThumbnailService::ClearAllDiskCache() {
  if (state_ && state_->disk_cache_service_) {
    state_->disk_cache_service_->ClearAll();
  }
}

void ThumbnailService::ClearProjectDiskCache() {
  if (state_ && state_->disk_cache_service_ && !state_->project_uuid_.empty()) {
    state_->disk_cache_service_->ClearProject(state_->project_uuid_);
  }
}

void ThumbnailService::FlushDiskCacheMetadata() {
  if (state_ && state_->disk_cache_service_) {
    state_->disk_cache_service_->FlushMetadata();
  }
}

auto ThumbnailService::GetDiskCacheStats() const -> DiskCacheStats {
  DiskCacheStats s;
  if (state_ && state_->disk_cache_service_) {
    auto raw           = state_->disk_cache_service_->GetStats();
    s.total_entries    = raw.total_entries;
    s.total_size_bytes = raw.total_size_bytes;
    s.hit_count        = raw.hit_count;
    s.miss_count       = raw.miss_count;
    s.max_entries      = raw.max_entries;
    s.enabled          = raw.enabled;
    s.cache_root_path  = raw.cache_root_path;
  }
  return s;
}

auto ThumbnailService::GetRenditionWorkCounts() const -> RenditionWorkCounts {
  if (!state_) {
    return {};
  }
  return {.source_decodes   = state_->source_decodes_.load(std::memory_order_relaxed),
          .pipeline_renders = state_->pipeline_renders_.load(std::memory_order_relaxed),
          .tier_scales      = state_->tier_scales_.load(std::memory_order_relaxed),
          .master_renders   = state_->master_renders_.load(std::memory_order_relaxed)};
}

auto ThumbnailService::GetWaitingMasterRenders() const -> std::size_t {
  auto st = state_;
  if (!st) {
    return 0;
  }
  std::unique_lock lock(st->cache_lock_);
  return st->master_queue_.size() + (st->master_running_job_.has_value() ? 1 : 0);
}

};  // namespace alcedo

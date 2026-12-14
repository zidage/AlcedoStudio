//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

// clang-format off
#include <volk.h>
#include <vma/vk_mem_alloc.h>
// clang-format on

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "edit/runtime/vulkan/vulkan_staging_buffers.hpp"
#include "edit/runtime/vulkan/vulkan_submission_split.hpp"
#include "utils/diagnostics/preview_performance_record.hpp"
#include "vulkan/vulkan_context.hpp"

namespace alcedo {

// vulkan_backend.hpp includes this header (VulkanBackend::CommandContext); the context keeps a
// pointer to the backend of its open recording only. vulkan_command_context.cpp includes the
// defining header.
class VulkanBackend;

/**
 * @brief The recording and submission state of the renders of one render device (plan section
 * 4.1).
 *
 * A render records its commands into one command buffer. `VulkanBackend::Submit` ends it and
 * submits it as one batch with a fence. A host download submits the recorded commands as a batch
 * of their own and waits for it, because the host needs the bytes at once (the same as the
 * blocking read of the OpenCL backend).
 *
 * The context owns:
 * - the command pool, the command buffers, and the fences; a completed batch returns its command
 *   buffer and its fence for reuse, so a stable render creates neither;
 * - the image layout record of the open recording: the images whose first use the recording
 *   moves from `VK_IMAGE_LAYOUT_UNDEFINED` to `VK_IMAGE_LAYOUT_GENERAL`. `VulkanBackend` adds
 *   them to its record of initialized images only when the batch is submitted;
 * - the staging memory of the uploads and the downloads (`VulkanStagingBuffers`);
 * - the barrier state: a new batch starts with a memory barrier that covers the earlier
 *   submissions of the queue, and a command after a write starts with a memory barrier.
 *
 * Every image of the pipeline is in `VK_IMAGE_LAYOUT_GENERAL` after its first use, so a barrier
 * of the context is a global memory barrier and no layout changes between commands.
 *
 * Export split (plan section 4.2, phase VK17): with @ref SetExportSplit, the render goes to the
 * queue in submissions of at most `VulkanSubmissionSplit::kBudgetNs` of GPU time, one in flight.
 * The dispatches (`RecordKernelDispatch`) and the image downloads record in bands that
 * @ref PlanBand sizes from the measured time per unit; a band that does not fit submits the
 * recording and waits for it first. A preview, a thumbnail, and a test render without the split
 * stay one submission each.
 *
 * The context uses `VulkanContext::Instance()` from its construction to its destruction. The
 * destructor waits for the submitted batches and drops a recording that was not submitted.
 * Not thread-safe; one render thread uses it.
 */
class VulkanCommandContext {
 public:
  /**
   * @brief GPU times of the batches of one preview request (`ALCEDO_PREVIEW_PERF_LOG`).
   *
   * The `_ns` fields are host times of `std::chrono::steady_clock`: submission, GPU start and GPU
   * end of the batches (GPU times through `VulkanContext::SamplePipelineClock`), and the return
   * of the fence wait that completed them. 0: not measured (no calibrated timestamps).
   */
  struct PreviewGpuTimes {
    double        pipeline_ms          = 0.0;
    double        display_copy_ms      = 0.0;
    std::uint32_t pipeline_batches     = 0;
    std::uint32_t display_copy_batches = 0;
    std::int64_t  pipeline_submit_ns   = 0;  ///< First pipeline batch.
    std::int64_t  pipeline_start_ns    = 0;  ///< First pipeline batch.
    std::int64_t  pipeline_end_ns      = 0;  ///< Last pipeline batch.
    std::int64_t  copy_submit_ns       = 0;
    std::int64_t  copy_start_ns        = 0;
    std::int64_t  copy_end_ns          = 0;
    std::int64_t  wait_return_ns       = 0;  ///< Last fence wait that completed a batch.
  };

  /// @throws std::logic_error Without a `VulkanContext`. @throws VulkanError From the pool.
  VulkanCommandContext();
  ~VulkanCommandContext();
  VulkanCommandContext(const VulkanCommandContext&)                             = delete;
  auto operator=(const VulkanCommandContext&) -> VulkanCommandContext&          = delete;
  VulkanCommandContext(VulkanCommandContext&&)                                  = delete;
  auto               operator=(VulkanCommandContext&&) -> VulkanCommandContext& = delete;

  [[nodiscard]] auto SubmissionId() const -> std::uint64_t { return submission_id_; }
  void               SetSubmissionId(std::uint64_t id) { submission_id_ = id; }

  /// True while a command buffer records commands that are not submitted.
  [[nodiscard]] auto IsRecording() const -> bool { return recording_ != VK_NULL_HANDLE; }
  /// Batches that are submitted and that no wait has completed yet.
  [[nodiscard]] auto SubmittedBatchCount() const -> std::size_t { return batches_.size(); }

  /**
   * @brief Marks that the last recorded command wrote memory. The next command of the recording
   * starts with a memory barrier.
   */
  void               NoteWrite() { unsynchronized_write_ = true; }

  [[nodiscard]] auto CommandBufferCreateCount() const -> std::uint64_t {
    return command_buffer_create_count_;
  }
  [[nodiscard]] auto FenceCreateCount() const -> std::uint64_t { return fence_create_count_; }
  /// Staging buffers of both directions that this context created.
  [[nodiscard]] auto StagingBufferCreateCount() const -> std::uint64_t {
    return upload_staging_.CreatedCount() + download_staging_.CreatedCount();
  }
  void ResetCounters();

  /// Measure preview batches using GPU timestamps, collected at the existing fence wait.
  void               SetPreviewTimingRequest(std::uint64_t request_id) noexcept;
  [[nodiscard]] auto PreviewTimingRequest() const noexcept -> std::uint64_t {
    return preview_request_id_;
  }
  [[nodiscard]] auto PreviewTimings() const noexcept -> const PreviewGpuTimes& {
    return preview_gpu_times_;
  }
  /// Timestamp the current diagnostic pass on the existing preview recording. Call End only
  /// after a successful Begin. The measured pass must finish in the same command buffer.
  [[nodiscard]] auto BeginPreviewPass(VulkanBackend& backend) -> bool;
  void               EndPreviewPass() noexcept;

  /// The name of this context in the queue trace of the preview diagnostics (a string literal).
  void SetQueueTraceSource(const char* source) noexcept { queue_trace_source_ = source; }

  // ---- Export split (plan section 4.2, phase VK17) -----------------------------------------

  /**
   * @brief Turns the export split on or off for the next commands. Turning it on clears the
   * measured submission times; the time table of the earlier renders stays.
   * @throws VulkanError When the first use cannot read the timestamp properties.
   */
  void               SetExportSplit(bool enabled);
  [[nodiscard]] auto ExportSplitEnabled() const -> bool { return split_enabled_; }
  /// The measured GPU time of each timed submission since the split was turned on, in ms.
  [[nodiscard]] auto SplitSubmissionMilliseconds() const -> std::vector<double>;
  /// Query pools of the split that this context created.
  [[nodiscard]] auto SplitQueryPoolCreateCount() const -> std::uint64_t {
    return split_ ? split_->QueryPoolCreateCount() : 0;
  }

  /**
   * @brief The units of @p key to record next, of @p remaining (at least 1).
   *
   * Without the split: all of @p remaining. With it: as many units as the estimate of the open
   * recording leaves room for; when not one more unit fits, the recording is submitted and waited
   * for first (`VulkanBackend::SynchronizeRecordedWork` on @p backend). Work of no known time
   * gets one unit, the probe.
   */
  [[nodiscard]] auto PlanBand(VulkanBackend& backend, const VulkanBandKey& key,
                              std::uint32_t remaining) -> VulkanBandPlan;
  /// Before the commands of a band in @p command_buffer: its first timestamp.
  void               BeginBand(VkCommandBuffer command_buffer) {
    if (split_enabled_) {
      split_->BeginBand(command_buffer);
    }
  }
  /**
   * @brief After the commands of a band in @p command_buffer: the timestamp of the band. A probe
   * with more units after it submits and waits when @p submit_probe, so the next band has the
   * measured time.
   */
  void               EndBand(VulkanBackend& backend, VkCommandBuffer command_buffer,
                             const VulkanBandKey& key, const VulkanBandPlan& plan,
                             bool submit_probe, std::string_view label);

 private:
  friend class VulkanBackend;

  // At most the Dehaze analysis and apply intervals occur in the same preview recording.
  static constexpr std::uint32_t kPreviewPassCapacity = 2;
  static constexpr std::uint32_t kBatchTimestampCount = 2;
  using PreviewPassTargets = std::array<diag::PreviewGpuSampleTarget, kPreviewPassCapacity>;

  struct Batch {
    std::uint64_t   serial         = 0;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    VkFence         fence          = VK_NULL_HANDLE;
    /// The timestamps of the export split, or null.
    VkQueryPool     query_pool     = VK_NULL_HANDLE;
    /// Start and end timestamps of a preview request (`SetPreviewTimingRequest`), or null.
    VkQueryPool     preview_pool         = VK_NULL_HANDLE;
    std::uint64_t   preview_request_id   = 0;
    bool            preview_display_copy = false;
    /// Host time of the submission (steady_clock ns) of a timed batch.
    std::int64_t    preview_submit_ns    = 0;
    PreviewPassTargets preview_passes{};
    std::uint32_t      preview_pass_count = 0;
  };
  /// The timestamp bits of the pipeline queue family as a mask; 0 when it writes none.
  void               EnsureTimestampMask() noexcept;

  /**
   * @brief The command buffer of the open recording; begins one when none is open, with a memory
   * barrier first. Records a memory barrier before the command when an earlier command of the
   * recording wrote memory.
   */
  [[nodiscard]] auto BeginCommand(VulkanBackend& backend) -> VkCommandBuffer;
  /// Records the move of @p image from `UNDEFINED` to `GENERAL` once in the recording.
  void               InitializeImageLayout(VkImage image, std::uint64_t resource_id);
  /// True when the open recording moves the image @p resource_id to `GENERAL`.
  [[nodiscard]] auto RecordsLayoutOf(std::uint64_t resource_id) const -> bool {
    return recorded_layouts_.contains(resource_id);
  }
  /// Records a barrier from the copy writes to host reads before a download.
  void                   RecordHostReadBarrier();

  /**
   * @brief Ends the recording and submits it with a fence as batch @p serial.
   * @return The resource ids whose layout the batch moved to `GENERAL`.
   * @throws VulkanError When `vkEndCommandBuffer` or the submission fails. The recording is then
   *         dropped; no batch exists for it.
   */
  auto                   SubmitRecording(std::uint64_t serial) -> std::vector<std::uint64_t>;
  /// Drops the open recording without a submission. Its staging ranges return to the free list.
  void                   DropRecording() noexcept;
  /**
   * @brief Waits for the fence of each submitted batch and takes back their command buffers and
   * fences. The staging memory of the batches stays until @ref RecycleStaging, so a download can
   * copy its bytes first.
   * @return The serial of the last batch, or 0 when no batch was submitted.
   * @throws VulkanError When a wait fails (for example `VK_ERROR_DEVICE_LOST`). The batches stay.
   */
  auto                   WaitSubmittedBatches() -> std::uint64_t;
  /// The staging memory of the batches up to @p completed_serial returns for reuse.
  void                   RecycleStaging(std::uint64_t completed_serial) noexcept;

  [[nodiscard]] auto     AcquireCommandBuffer() -> VkCommandBuffer;
  [[nodiscard]] auto     AcquireFence() -> VkFence;
  void                   RecordMemoryBarrier(VkCommandBuffer command_buffer);
  void                   BeginPreviewBatch(VkCommandBuffer command_buffer);
  /// Adds the timestamps of @p batch to the preview times; @p clock maps them to host time.
  void                   ReadPreviewBatch(const Batch&                                                     batch,
                                          const std::optional<vulkan::VulkanContext::PipelineClockSample>& clock,
                                          std::int64_t wait_return_ns) noexcept;

  vulkan::VulkanContext* context_;
  const VolkDeviceTable* functions_;
  VkDevice               device_;
  VkCommandPool          pool_                 = VK_NULL_HANDLE;
  VkCommandBuffer        recording_            = VK_NULL_HANDLE;
  /// The backend whose resources the open recording uses.
  VulkanBackend*         recording_backend_    = nullptr;
  bool                   unsynchronized_write_ = false;
  std::unordered_set<std::uint64_t> recorded_layouts_;
  std::vector<Batch>                batches_;
  std::vector<VkCommandBuffer>      free_command_buffers_;
  std::vector<VkFence>              free_fences_;
  VulkanStagingBuffers              upload_staging_;
  VulkanStagingBuffers              download_staging_;
  std::uint64_t                     submission_id_               = 0;
  std::uint64_t                     command_buffer_create_count_ = 0;
  std::uint64_t                     fence_create_count_          = 0;
  /// The export split; created by the first @ref SetExportSplit(true).
  std::unique_ptr<VulkanSubmissionSplit> split_;
  bool                                   split_enabled_ = false;
  // Each pool follows its command buffer and is reused only after that buffer's fence signals.
  std::unordered_map<VkCommandBuffer, VkQueryPool> preview_pools_;
  VkQueryPool                                      recording_preview_pool_ = VK_NULL_HANDLE;
  std::uint64_t                                    preview_request_id_     = 0;
  std::uint64_t                                    preview_timestamp_mask_ = 0;
  bool                                             preview_display_copy_   = false;
  const char*                                      queue_trace_source_     = "pipeline";
  PreviewGpuTimes                                  preview_gpu_times_;
  PreviewPassTargets                               recording_preview_passes_{};
  std::uint32_t                                    recording_preview_pass_count_ = 0;
};

}  // namespace alcedo

#endif  // HAVE_VULKAN

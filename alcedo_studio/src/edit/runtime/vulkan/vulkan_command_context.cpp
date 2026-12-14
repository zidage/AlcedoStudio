//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/runtime/vulkan/vulkan_command_context.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "utils/logging/log.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan/vulkan_result.hpp"

namespace alcedo {

using vulkan::ThrowIfVulkanError;

namespace {

/// The host clock of the preview timing (the clock of `VulkanContext::SamplePipelineClock`).
auto SteadyNowNs() -> std::int64_t {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

VulkanCommandContext::VulkanCommandContext()
    : context_(&vulkan::VulkanContext::Instance()),
      functions_(&context_->PipelineDeviceFunctions()),
      device_(context_->PipelineQueue().device),
      upload_staging_(context_->PipelineAllocator(), VulkanStagingDirection::Upload),
      download_staging_(context_->PipelineAllocator(), VulkanStagingDirection::Download) {
  VkCommandPoolCreateInfo pool_info{};
  pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pool_info.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pool_info.queueFamilyIndex = context_->PipelineQueue().family_index;
  ThrowIfVulkanError(functions_->vkCreateCommandPool(device_, &pool_info, nullptr, &pool_),
                     "vkCreateCommandPool");
}

VulkanCommandContext::~VulkanCommandContext() {
  try {
    (void)WaitSubmittedBatches();
  } catch (const std::exception& error) {
    // A lost device: the driver completes nothing more, and the objects are destroyed anyway.
    ALCEDO_LOG_ERROR(Gpu) << "VulkanCommandContext: the wait at destruction failed: "
                          << error.what();
  }
  DropRecording();
  for (const auto& batch : batches_) {
    free_fences_.push_back(batch.fence);
    if (split_) {
      split_->ReleasePool(batch.query_pool);
    }
  }
  batches_.clear();
  for (const VkFence fence : free_fences_) {
    functions_->vkDestroyFence(device_, fence, nullptr);
  }
  for (const auto& entry : preview_pools_) {
    functions_->vkDestroyQueryPool(device_, entry.second, nullptr);
  }
  // Destroying the pool frees its command buffers.
  functions_->vkDestroyCommandPool(device_, pool_, nullptr);
}

void VulkanCommandContext::SetPreviewTimingRequest(std::uint64_t request_id) noexcept {
  preview_request_id_ = request_id;
  preview_gpu_times_  = {};
  if (request_id != 0) {
    // Every context then times its batches, so a request shows what ran ahead of it (#1269).
    context_->EnableQueueTrace();
  }
}

auto VulkanCommandContext::BeginPreviewPass(VulkanBackend& backend) -> bool {
  if (preview_request_id_ == 0 || recording_preview_pass_count_ == kPreviewPassCapacity) {
    return false;
  }
  const auto target = diag::PreviewPerformance::CurrentGpuSampleTarget();
  if (!target.valid || target.request_id != preview_request_id_) {
    return false;
  }
  const auto command = BeginCommand(backend);
  if (recording_preview_pool_ == VK_NULL_HANDLE) {
    return false;
  }
  recording_preview_passes_[recording_preview_pass_count_] = target;
  const auto query = kBatchTimestampCount + 2 * recording_preview_pass_count_;
  functions_->vkCmdWriteTimestamp2(command, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   recording_preview_pool_, query);
  return true;
}

void VulkanCommandContext::EndPreviewPass() noexcept {
  const auto query = kBatchTimestampCount + 2 * recording_preview_pass_count_ + 1;
  functions_->vkCmdWriteTimestamp2(recording_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   recording_preview_pool_, query);
  ++recording_preview_pass_count_;
}

void VulkanCommandContext::EnsureTimestampMask() noexcept {
  if (preview_timestamp_mask_ != 0) {
    return;
  }
  for (const auto& family : context_->Capabilities().queue_families) {
    if (family.index == context_->PipelineQueue().family_index) {
      const auto bits         = family.timestamp_valid_bits;
      preview_timestamp_mask_ = bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bits) - 1;
      break;
    }
  }
}

void VulkanCommandContext::BeginPreviewBatch(VkCommandBuffer command_buffer) {
  if (preview_request_id_ == 0 && !context_->QueueTraceEnabled()) {
    return;
  }
  EnsureTimestampMask();
  if (preview_timestamp_mask_ == 0) {
    return;
  }
  auto [entry, inserted] = preview_pools_.try_emplace(command_buffer, VK_NULL_HANDLE);
  if (inserted) {
    VkQueryPoolCreateInfo info{};
    info.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType  = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = kBatchTimestampCount + 2 * kPreviewPassCapacity;
    if (functions_->vkCreateQueryPool(device_, &info, nullptr, &entry->second) != VK_SUCCESS) {
      preview_pools_.erase(entry);
      return;
    }
  }
  recording_preview_pool_ = entry->second;
  functions_->vkCmdResetQueryPool(command_buffer, recording_preview_pool_, 0,
                                  kBatchTimestampCount + 2 * kPreviewPassCapacity);
  functions_->vkCmdWriteTimestamp2(command_buffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   recording_preview_pool_, 0);
}

void VulkanCommandContext::ReadPreviewBatch(
    const Batch& batch, const std::optional<vulkan::VulkanContext::PipelineClockSample>& clock,
    std::int64_t wait_return_ns) noexcept {
  if (batch.preview_pool == VK_NULL_HANDLE) {
    return;
  }
  std::array<std::uint64_t, 2> ticks{};
  if (functions_->vkGetQueryPoolResults(device_, batch.preview_pool, 0, 2, sizeof(ticks),
                                        ticks.data(), sizeof(ticks[0]),
                                        VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
    return;
  }
  const double period  = context_->Capabilities().limits.timestampPeriod;
  const auto   elapsed = (ticks[1] - ticks[0]) & preview_timestamp_mask_;
  const double ms      = static_cast<double>(elapsed) * period * 1.0e-6;
  // Host time of a timestamp: the signed tick distance to the clock sample, within the valid bits.
  const auto   host_ns = [&](std::uint64_t tick) -> std::int64_t {
    if (!clock.has_value()) {
      return 0;
    }
    auto delta = static_cast<std::int64_t>((tick - clock->device_ticks) & preview_timestamp_mask_);
    if (preview_timestamp_mask_ != ~std::uint64_t{0} &&
        static_cast<std::uint64_t>(delta) > preview_timestamp_mask_ / 2) {
      delta -= static_cast<std::int64_t>(preview_timestamp_mask_) + 1;
    }
    return clock->host_ns +
           static_cast<std::int64_t>(std::llround(static_cast<double>(delta) * period));
  };
  if (clock.has_value()) {
    context_->NoteQueueBatch(
        {queue_trace_source_, batch.preview_submit_ns, host_ns(ticks[0]), host_ns(ticks[1])});
  }
  if (batch.preview_request_id == 0 || batch.preview_request_id != preview_request_id_) {
    return;
  }
  for (std::uint32_t i = 0; i < batch.preview_pass_count; ++i) {
    std::array<std::uint64_t, 2> pass_ticks{};
    const auto                   query  = kBatchTimestampCount + 2 * i;
    const auto                   result = functions_->vkGetQueryPoolResults(
        device_, batch.preview_pool, query, 2, sizeof(pass_ticks), pass_ticks.data(),
        sizeof(pass_ticks[0]), VK_QUERY_RESULT_64_BIT);
    const auto& target   = batch.preview_passes[i];
    const auto  duration = static_cast<std::int64_t>(std::llround(
        static_cast<double>((pass_ticks[1] - pass_ticks[0]) & preview_timestamp_mask_) * period));
    diag::PreviewPerformance::NoteGpuDuration(target.request_id, target.pass_index, target.is_sub,
                                              target.sub_index, result == VK_SUCCESS ? duration : 0,
                                              result == VK_SUCCESS
                                                  ? diag::PreviewGpuTimeStatus::Available
                                                  : diag::PreviewGpuTimeStatus::Failed);
  }
  auto& times = preview_gpu_times_;
  if (clock.has_value()) {
    times.wait_return_ns = std::max(times.wait_return_ns, wait_return_ns);
  }
  if (batch.preview_display_copy) {
    times.display_copy_ms += ms;
    if (times.display_copy_batches++ == 0) {
      times.copy_submit_ns = clock.has_value() ? batch.preview_submit_ns : 0;
      times.copy_start_ns  = host_ns(ticks[0]);
    }
    times.copy_end_ns = host_ns(ticks[1]);
  } else {
    times.pipeline_ms += ms;
    if (times.pipeline_batches++ == 0) {
      times.pipeline_submit_ns = clock.has_value() ? batch.preview_submit_ns : 0;
      times.pipeline_start_ns  = host_ns(ticks[0]);
    }
    times.pipeline_end_ns = host_ns(ticks[1]);
  }
}

void VulkanCommandContext::ResetCounters() {
  command_buffer_create_count_ = 0;
  fence_create_count_          = 0;
  upload_staging_.ResetCreatedCount();
  download_staging_.ResetCreatedCount();
}

auto VulkanCommandContext::BeginCommand(VulkanBackend& backend) -> VkCommandBuffer {
  if (recording_ != VK_NULL_HANDLE) {
    if (recording_backend_ != &backend) {
      throw std::logic_error(
          "VulkanCommandContext: the open recording belongs to another VulkanBackend");
    }
    if (unsynchronized_write_) {
      RecordMemoryBarrier(recording_);
      unsynchronized_write_ = false;
    }
    return recording_;
  }
  // The backend refuses a second recording for itself before any object is taken.
  backend.NoteRecordingOpened(*this);
  VkCommandBuffer command_buffer = VK_NULL_HANDLE;
  try {
    command_buffer = AcquireCommandBuffer();
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    ThrowIfVulkanError(functions_->vkBeginCommandBuffer(command_buffer, &begin_info),
                       "vkBeginCommandBuffer");
    // The first command of a batch waits for the writes of the earlier submissions of the queue.
    RecordMemoryBarrier(command_buffer);
    if (split_enabled_) {
      split_->OpenRecording(command_buffer);
    }
    BeginPreviewBatch(command_buffer);
  } catch (...) {
    if (command_buffer != VK_NULL_HANDLE) {
      (void)functions_->vkResetCommandBuffer(command_buffer, 0);
      free_command_buffers_.push_back(command_buffer);
    }
    backend.NoteRecordingClosed(*this);
    throw;
  }
  recording_            = command_buffer;
  recording_backend_    = &backend;
  unsynchronized_write_ = false;
  return recording_;
}

void VulkanCommandContext::InitializeImageLayout(VkImage image, std::uint64_t resource_id) {
  if (recorded_layouts_.contains(resource_id)) {
    return;
  }
  VkImageMemoryBarrier2 barrier{};
  barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  barrier.srcStageMask        = VK_PIPELINE_STAGE_2_NONE;
  barrier.srcAccessMask       = VK_ACCESS_2_NONE;
  barrier.dstStageMask        = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.dstAccessMask       = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image               = image;
  barrier.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo dependency{};
  dependency.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers    = &barrier;
  functions_->vkCmdPipelineBarrier2(recording_, &dependency);
  recorded_layouts_.insert(resource_id);
}

void VulkanCommandContext::RecordHostReadBarrier() {
  VkMemoryBarrier2 barrier{};
  barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  barrier.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
  VkDependencyInfo dependency{};
  dependency.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dependency.memoryBarrierCount = 1;
  dependency.pMemoryBarriers    = &barrier;
  functions_->vkCmdPipelineBarrier2(recording_, &dependency);
}

void VulkanCommandContext::RecordMemoryBarrier(VkCommandBuffer command_buffer) {
  VkMemoryBarrier2 barrier{};
  barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
  barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  barrier.dstStageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  VkDependencyInfo dependency{};
  dependency.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dependency.memoryBarrierCount = 1;
  dependency.pMemoryBarriers    = &barrier;
  functions_->vkCmdPipelineBarrier2(command_buffer, &dependency);
}

auto VulkanCommandContext::SubmitRecording(std::uint64_t serial) -> std::vector<std::uint64_t> {
  if (recording_ == VK_NULL_HANDLE) {
    return {};
  }
  // Every allocation comes before the submission: after it, nothing may fail.
  std::vector<std::uint64_t> initialized;
  VkQueryPool                query_pool = VK_NULL_HANDLE;
  try {
    initialized.assign(recorded_layouts_.begin(), recorded_layouts_.end());
    if (split_ && split_->RecordingIsTimed()) {
      query_pool = split_->CloseRecording(recording_);
    }
    if (recording_preview_pool_ != VK_NULL_HANDLE) {
      functions_->vkCmdWriteTimestamp2(recording_, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                       recording_preview_pool_, 1);
    }
    ThrowIfVulkanError(functions_->vkEndCommandBuffer(recording_), "vkEndCommandBuffer");
    batches_.reserve(batches_.size() + 1);
    const VkFence             fence = AcquireFence();

    VkCommandBufferSubmitInfo command_info{};
    command_info.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    command_info.commandBuffer = recording_;
    VkSubmitInfo2 submit{};
    submit.sType                  = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos    = &command_info;
    const std::int64_t submit_ns  = recording_preview_pool_ != VK_NULL_HANDLE ? SteadyNowNs() : 0;
    try {
      context_->SubmitToPipelineQueue(submit, fence);
    } catch (...) {
      free_fences_.push_back(fence);
      throw;
    }
    vulkan::NoteVulkanSubmit();
    batches_.push_back(Batch{serial, recording_, fence, query_pool, recording_preview_pool_,
                             preview_request_id_, preview_display_copy_, submit_ns,
                             recording_preview_passes_, recording_preview_pass_count_});
  } catch (...) {
    if (split_) {
      split_->ReleasePool(query_pool);
    }
    DropRecording();
    throw;
  }
  upload_staging_.CloseRecording(serial);
  download_staging_.CloseRecording(serial);
  recorded_layouts_.clear();
  recording_backend_->NoteRecordingClosed(*this);
  recording_            = VK_NULL_HANDLE;
  recording_backend_    = nullptr;
  unsynchronized_write_ = false;
  recording_preview_pool_ = VK_NULL_HANDLE;
  preview_display_copy_   = false;
  recording_preview_pass_count_ = 0;
  return initialized;
}

void VulkanCommandContext::DropRecording() noexcept {
  if (recording_ == VK_NULL_HANDLE) {
    return;
  }
  (void)functions_->vkResetCommandBuffer(recording_, 0);
  try {
    free_command_buffers_.push_back(recording_);
  } catch (...) {
    functions_->vkFreeCommandBuffers(device_, pool_, 1, &recording_);
  }
  upload_staging_.DiscardRecording();
  download_staging_.DiscardRecording();
  if (split_) {
    split_->DiscardRecording();
  }
  recorded_layouts_.clear();
  if (recording_backend_ != nullptr) {
    recording_backend_->NoteRecordingClosed(*this);
  }
  recording_            = VK_NULL_HANDLE;
  recording_backend_    = nullptr;
  unsynchronized_write_ = false;
  recording_preview_pool_ = VK_NULL_HANDLE;
  preview_display_copy_   = false;
  recording_preview_pass_count_ = 0;
}

auto VulkanCommandContext::WaitSubmittedBatches() -> std::uint64_t {
  if (batches_.empty()) {
    return 0;
  }
  // The batches are in submission order: the fence of the last one covers every earlier batch of
  // the queue, but each fence must signal before it is reset for reuse.
  std::vector<VkFence> fences;
  fences.reserve(batches_.size());
  for (const auto& batch : batches_) {
    fences.push_back(batch.fence);
  }
  ThrowIfVulkanError(
      functions_->vkWaitForFences(device_, static_cast<std::uint32_t>(fences.size()), fences.data(),
                                  VK_TRUE, (std::numeric_limits<std::uint64_t>::max)()),
      "vkWaitForFences");
  vulkan::NoteVulkanWait();
  // Preview timing: the return of the wait, and one clock sample for the timestamps of the batches.
  const bool          timed = std::any_of(batches_.begin(), batches_.end(), [](const Batch& batch) {
    return batch.preview_pool != VK_NULL_HANDLE;
  });
  const std::int64_t  wait_return_ns = timed ? SteadyNowNs() : 0;
  const auto          clock          = timed ? context_->SamplePipelineClock()
                                             : std::optional<vulkan::VulkanContext::PipelineClockSample>{};
  const std::uint64_t last_serial = batches_.back().serial;
  free_command_buffers_.reserve(free_command_buffers_.size() + batches_.size());
  free_fences_.reserve(free_fences_.size() + batches_.size());
  for (const auto& batch : batches_) {
    free_command_buffers_.push_back(batch.command_buffer);
    free_fences_.push_back(batch.fence);
    ReadPreviewBatch(batch, clock, wait_return_ns);
    if (split_) {
      split_->ReadCompleted(batch.query_pool);
    }
  }
  batches_.clear();
  return last_serial;
}

void VulkanCommandContext::SetExportSplit(bool enabled) {
  if (enabled && !split_) {
    const auto&   capabilities = context_->Capabilities();
    std::uint32_t valid_bits   = 0;
    for (const auto& family : capabilities.queue_families) {
      if (family.index == context_->PipelineQueue().family_index) {
        valid_bits = family.timestamp_valid_bits;
      }
    }
    if (valid_bits == 0) {
      throw std::runtime_error(
          "VulkanCommandContext: the pipeline queue family writes no timestamps; the export "
          "split needs them");
    }
    split_ = std::make_unique<VulkanSubmissionSplit>(
        *functions_, device_, static_cast<double>(capabilities.limits.timestampPeriod),
        valid_bits);
  }
  if (enabled) {
    split_->ClearMeasurements();
  }
  split_enabled_ = enabled;
}

auto VulkanCommandContext::SplitSubmissionMilliseconds() const -> std::vector<double> {
  return split_ ? split_->SubmissionMilliseconds() : std::vector<double>{};
}

auto VulkanCommandContext::PlanBand(VulkanBackend& backend, const VulkanBandKey& key,
                                    std::uint32_t remaining) -> VulkanBandPlan {
  if (!split_enabled_ || remaining == 0) {
    return {remaining, false};
  }
  // A submission waits for its fence and reads its timestamps, so the time table is read again
  // after each one.
  const auto submit = [&] { backend.SynchronizeRecordedWork(*this); };
  if (IsRecording() && split_->RecordingIsTimed() && !split_->HasTimestampRoom()) {
    submit();
  }
  double recorded = IsRecording() ? split_->RecordedEstimateNs() : 0.0;
  auto   unit     = split_->UnitNs(key);
  if (!unit.has_value()) {
    if (recorded > 0.0 && recorded + VulkanSubmissionSplit::kUnknownUnitNs >
                              VulkanSubmissionSplit::kFillNs) {
      submit();
      unit = split_->UnitNs(key);
    }
    if (!unit.has_value()) {
      return {1, remaining > 1};
    }
    recorded = IsRecording() ? split_->RecordedEstimateNs() : 0.0;
  }
  if (recorded > 0.0 && VulkanSubmissionSplit::kFillNs - recorded < *unit * split_->Slowdown()) {
    submit();
    unit     = split_->UnitNs(key);
    recorded = 0.0;
  }
  *unit *= split_->Slowdown();
  // A unit above the fill time runs alone in its submission.
  const double room  = VulkanSubmissionSplit::kFillNs - recorded;
  const double fit   = *unit > 0.0 ? std::floor(room / *unit) : static_cast<double>(remaining);
  const double ramp  = static_cast<double>(VulkanSubmissionSplit::kBandGrowth) *
                      std::max<std::uint32_t>(1, split_->MeasuredUnits(key));
  const auto   units = static_cast<std::uint32_t>(
      std::clamp(std::min(fit, ramp), 1.0, static_cast<double>(remaining)));
  return {units, false};
}

void VulkanCommandContext::EndBand(VulkanBackend& backend, VkCommandBuffer command_buffer,
                                   const VulkanBandKey& key, const VulkanBandPlan& plan,
                                   bool submit_probe, std::string_view label) {
  if (!split_enabled_) {
    return;
  }
  split_->EndBand(command_buffer, key, plan.units, label);
  if (plan.probe && submit_probe) {
    backend.SynchronizeRecordedWork(*this);
  }
}

void VulkanCommandContext::RecycleStaging(std::uint64_t completed_serial) noexcept {
  upload_staging_.Recycle(completed_serial);
  download_staging_.Recycle(completed_serial);
}

auto VulkanCommandContext::AcquireCommandBuffer() -> VkCommandBuffer {
  if (!free_command_buffers_.empty()) {
    const VkCommandBuffer command_buffer = free_command_buffers_.back();
    free_command_buffers_.pop_back();
    return command_buffer;
  }
  VkCommandBufferAllocateInfo allocate_info{};
  allocate_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  allocate_info.commandPool        = pool_;
  allocate_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  allocate_info.commandBufferCount = 1;
  VkCommandBuffer command_buffer   = VK_NULL_HANDLE;
  ThrowIfVulkanError(functions_->vkAllocateCommandBuffers(device_, &allocate_info, &command_buffer),
                     "vkAllocateCommandBuffers");
  ++command_buffer_create_count_;
  return command_buffer;
}

auto VulkanCommandContext::AcquireFence() -> VkFence {
  if (!free_fences_.empty()) {
    const VkFence fence = free_fences_.back();
    ThrowIfVulkanError(functions_->vkResetFences(device_, 1, &fence), "vkResetFences");
    free_fences_.pop_back();
    return fence;
  }
  VkFenceCreateInfo fence_info{};
  fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  VkFence fence    = VK_NULL_HANDLE;
  ThrowIfVulkanError(functions_->vkCreateFence(device_, &fence_info, nullptr, &fence),
                     "vkCreateFence");
  ++fence_create_count_;
  return fence;
}

}  // namespace alcedo

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_submission_split.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>

#include "utils/logging/log.hpp"
#include "vulkan/vulkan_result.hpp"

namespace alcedo {

using vulkan::ThrowIfVulkanError;

namespace {

void WriteTimestamp(const VolkDeviceTable& functions, VkCommandBuffer command_buffer,
                    VkQueryPool pool, std::uint32_t query) {
  // The timestamp is written when every earlier command of the queue is complete.
  functions.vkCmdWriteTimestamp2(command_buffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, pool, query);
}

}  // namespace

VulkanSubmissionSplit::VulkanSubmissionSplit(const VolkDeviceTable& functions, VkDevice device,
                                             double period_ns, std::uint32_t valid_bits)
    : functions_(&functions),
      device_(device),
      period_ns_(period_ns),
      valid_mask_(valid_bits >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << valid_bits) - 1) {}

VulkanSubmissionSplit::~VulkanSubmissionSplit() {
  for (const VkQueryPool pool : all_pools_) {
    functions_->vkDestroyQueryPool(device_, pool, nullptr);
  }
}

auto VulkanSubmissionSplit::AcquirePool() -> VkQueryPool {
  if (!free_pools_.empty()) {
    const VkQueryPool pool = free_pools_.back();
    free_pools_.pop_back();
    return pool;
  }
  VkQueryPoolCreateInfo info{};
  info.sType       = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
  info.queryType   = VK_QUERY_TYPE_TIMESTAMP;
  info.queryCount  = kQueryCapacity;
  VkQueryPool pool = VK_NULL_HANDLE;
  ThrowIfVulkanError(functions_->vkCreateQueryPool(device_, &info, nullptr, &pool),
                     "vkCreateQueryPool");
  all_pools_.reserve(all_pools_.size() + 1);
  free_pools_.reserve(all_pools_.size() + 1);
  all_pools_.push_back(pool);
  ++pool_create_count_;
  return pool;
}

void VulkanSubmissionSplit::OpenRecording(VkCommandBuffer command_buffer) {
  recording_pool_ = AcquirePool();
  recording_slots_.clear();
  recorded_estimate_ns_ = 0.0;
  band_begin_           = 0;
  functions_->vkCmdResetQueryPool(command_buffer, recording_pool_, 0, kQueryCapacity);
  WriteTimestamp(*functions_, command_buffer, recording_pool_, 0);
  next_query_ = 1;
}

void VulkanSubmissionSplit::BeginBand(VkCommandBuffer command_buffer) {
  band_begin_ = 0;
  if (recording_pool_ == VK_NULL_HANDLE || !HasTimestampRoom()) {
    return;
  }
  band_begin_ = next_query_++;
  WriteTimestamp(*functions_, command_buffer, recording_pool_, band_begin_);
}

void VulkanSubmissionSplit::EndBand(VkCommandBuffer command_buffer, const VulkanBandKey& key,
                                    std::uint32_t units, std::string_view label) {
  if (recording_pool_ == VK_NULL_HANDLE) {
    return;
  }
  const auto   unit     = UnitNs(key);
  // The estimate without the slowdown: the slowdown is the ratio to this value.
  const double estimate = unit.has_value() ? *unit * units : kUnknownUnitNs * units;
  recorded_estimate_ns_ += unit.has_value() ? estimate * slowdown_ : estimate;
  if (band_begin_ == 0) {
    return;  // no room for its timestamps: the band counts in the estimate only
  }
  const std::uint32_t band_end = next_query_++;
  WriteTimestamp(*functions_, command_buffer, recording_pool_, band_end);
  recording_slots_.push_back(
      Slot{key, units, band_begin_, band_end, estimate, unit.has_value(), std::string(label)});
  band_begin_ = 0;
}

auto VulkanSubmissionSplit::CloseRecording(VkCommandBuffer command_buffer) -> VkQueryPool {
  if (recording_pool_ == VK_NULL_HANDLE) {
    return VK_NULL_HANDLE;
  }
  const std::uint32_t last = next_query_++;
  WriteTimestamp(*functions_, command_buffer, recording_pool_, last);
  const VkQueryPool pool = std::exchange(recording_pool_, VK_NULL_HANDLE);
  submitted_[pool]       = SubmittedRecording{std::move(recording_slots_), last + 1};
  recording_slots_.clear();
  recorded_estimate_ns_ = 0.0;
  next_query_           = 0;
  band_begin_           = 0;
  return pool;
}

void VulkanSubmissionSplit::DiscardRecording() noexcept {
  if (recording_pool_ == VK_NULL_HANDLE) {
    return;
  }
  free_pools_.push_back(std::exchange(recording_pool_, VK_NULL_HANDLE));
  recording_slots_.clear();
  recorded_estimate_ns_ = 0.0;
  next_query_           = 0;
  band_begin_           = 0;
}

void VulkanSubmissionSplit::ReleasePool(VkQueryPool pool) noexcept {
  if (pool == VK_NULL_HANDLE) {
    return;
  }
  submitted_.erase(pool);
  free_pools_.push_back(pool);
}

void VulkanSubmissionSplit::ReadCompleted(VkQueryPool pool) noexcept {
  if (pool == VK_NULL_HANDLE) {
    return;
  }
  const auto found = submitted_.find(pool);
  if (found == submitted_.end()) {
    free_pools_.push_back(pool);
    return;
  }
  const SubmittedRecording recording = std::move(found->second);
  submitted_.erase(found);
  free_pools_.push_back(pool);

  std::array<std::uint64_t, kQueryCapacity> ticks{};
  const std::uint32_t                       count  = recording.query_count;
  const VkResult                            result = functions_->vkGetQueryPoolResults(
      device_, pool, 0, count, sizeof(std::uint64_t) * count, ticks.data(), sizeof(std::uint64_t),
      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
  if (result != VK_SUCCESS) {
    ALCEDO_LOG_WARN(Gpu) << "VulkanSubmissionSplit: vkGetQueryPoolResults returned "
                         << static_cast<int>(result) << "; the submission is not measured";
    return;
  }
  const auto elapsed_ns = [&](std::uint32_t from, std::uint32_t to) {
    const std::uint64_t delta = (ticks[to] - ticks[from]) & valid_mask_;
    return static_cast<double>(delta) * period_ns_;
  };
  try {
    const double submission_ns = elapsed_ns(0, count - 1);
    submission_ms_.push_back(submission_ns * 1.0e-6);
    if (submission_ns > kBudgetNs) {
      // The breakdown names the bands whose estimate was low (alcedo.gpu.debug).
      std::string bands;
      for (const auto& slot : recording.bands) {
        bands += " " + slot.label + "x" + std::to_string(slot.units) + "=" +
                 std::to_string(elapsed_ns(slot.begin, slot.end) * 1.0e-6) + "/" +
                 std::to_string(slot.estimate_ns * 1.0e-6);
      }
      ALCEDO_LOG_DEBUG(Gpu) << "vulkan.split.over_budget ms=" << submission_ns * 1.0e-6
                            << " bands(measured/estimate ms):" << bands;
    }
    double band_ns     = 0.0;
    double estimate_ns = 0.0;
    for (const auto& slot : recording.bands) {
      if (slot.estimate_ns > 0.0 && slot.estimated_from_table) {
        band_ns += elapsed_ns(slot.begin, slot.end);
        estimate_ns += slot.estimate_ns;
      }
    }
    // Submissions with little estimated work measure mostly the cost of a submission.
    if (estimate_ns >= 0.1 * kFillNs) {
      const double ratio = band_ns / estimate_ns;
      slowdown_ = std::clamp(std::max(ratio, 0.5 * (slowdown_ + ratio)), 1.0, kMaxSlowdown);
    }
    for (const auto& slot : recording.bands) {
      if (slot.units == 0) {
        continue;
      }
      const double measured  = elapsed_ns(slot.begin, slot.end) / slot.units;
      auto [entry, inserted] = unit_ns_.try_emplace(slot.key, measured);
      if (!inserted) {
        // A longer measurement applies at once; a shorter one moves the estimate half way.
        entry->second = std::max(measured, 0.5 * (entry->second + measured));
      }
      auto& units = measured_units_[slot.key];
      units       = std::max(units, slot.units);
    }
  } catch (...) {
    // A failed allocation loses one measurement; the next submission measures again.
  }
}

auto VulkanSubmissionSplit::MeasuredUnits(const VulkanBandKey& key) const -> std::uint32_t {
  const auto found = measured_units_.find(key);
  return found == measured_units_.end() ? 0 : found->second;
}

auto VulkanSubmissionSplit::UnitNs(const VulkanBandKey& key) const -> std::optional<double> {
  const auto found = unit_ns_.find(key);
  if (found == unit_ns_.end()) {
    return std::nullopt;
  }
  constexpr double kMiB = 1024.0 * 1024.0;
  switch (key.kind) {
    case VulkanBandKind::Upload:
      return std::max(found->second, kHostCopyNsPerMiB * kVulkanUploadBandBytes / kMiB);
    case VulkanBandKind::Download:
      // operation: the bytes of one row.
      return std::max(found->second, kHostCopyNsPerMiB * static_cast<double>(key.operation) *
                                         kVulkanDownloadBandRows / kMiB);
    case VulkanBandKind::Dispatch:
      break;
  }
  return found->second;
}

}  // namespace alcedo

#endif  // HAVE_VULKAN

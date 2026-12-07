//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan/nn/vulkan_nn_stage_profiler.hpp"

#include <iomanip>
#include <sstream>
#include <stdexcept>

#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_result.hpp"

namespace alcedo::vulkan::nn {
namespace {

thread_local NnStageProfiler* g_active_profiler = nullptr;

void WriteTimestamp(const VolkDeviceTable& functions, VkCommandBuffer command_buffer,
                    VkQueryPool pool, std::uint32_t query) {
  functions.vkCmdWriteTimestamp2(command_buffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, pool, query);
}

void AppendJsonString(std::ostringstream& out, const std::string& text) {
  out << '"';
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out << '\\';
    }
    out << c;
  }
  out << '"';
}

}  // namespace

NnStageProfiler::NnStageProfiler(std::uint32_t max_stages) {
  auto& context = VulkanContext::Instance();
  functions_    = &context.PipelineDeviceFunctions();
  device_       = context.PipelineQueue().device;
  if (max_stages == 0) {
    throw std::invalid_argument("NnStageProfiler: max_stages must be positive");
  }
  const auto&   capabilities = context.Capabilities();
  const auto    family       = context.PipelineQueue().family_index;
  std::uint32_t valid_bits   = 0;
  for (const auto& queue_family : capabilities.queue_families) {
    if (queue_family.index == family) {
      valid_bits = queue_family.timestamp_valid_bits;
    }
  }
  if (valid_bits == 0) {
    throw std::runtime_error("NnStageProfiler: the pipeline queue family " +
                             std::to_string(family) + " has no timestamps");
  }
  valid_mask_ = valid_bits >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << valid_bits) - 1);
  period_ns_  = static_cast<double>(capabilities.limits.timestampPeriod);
  max_stages_ = max_stages;

  VkQueryPoolCreateInfo info{};
  info.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
  info.queryType  = VK_QUERY_TYPE_TIMESTAMP;
  info.queryCount = max_stages * 2;
  ThrowIfVulkanError(functions_->vkCreateQueryPool(device_, &info, nullptr, &pool_),
                     "vkCreateQueryPool");
}

NnStageProfiler::~NnStageProfiler() {
  if (pool_ != VK_NULL_HANDLE) {
    functions_->vkDestroyQueryPool(device_, pool_, nullptr);
  }
}

void NnStageProfiler::BeginSession(VulkanBackend& backend, VulkanCommandContext& command_context) {
  if (stage_open_) {
    throw std::logic_error("NnStageProfiler::BeginSession: a stage is open");
  }
  const VkCommandBuffer command_buffer = backend.BeginCommand(command_context);
  functions_->vkCmdResetQueryPool(command_buffer, pool_, 0, max_stages_ * 2);
  records_.clear();
  timings_.clear();
  session_open_ = true;
}

void NnStageProfiler::BeginStage(std::string_view name, VulkanBackend& backend,
                                 VulkanCommandContext& command_context) {
  if (!session_open_) {
    throw std::logic_error("NnStageProfiler::BeginStage: no session");
  }
  if (stage_open_) {
    throw std::logic_error("NnStageProfiler::BeginStage: stage '" + records_.back().name +
                           "' is open");
  }
  if (records_.size() >= max_stages_) {
    throw std::logic_error("NnStageProfiler::BeginStage: more than " + std::to_string(max_stages_) +
                           " stages in one session");
  }
  const auto query = static_cast<std::uint32_t>(records_.size() * 2);
  // BeginCommand records the barrier after an earlier write, so the timestamp follows it.
  WriteTimestamp(*functions_, backend.BeginCommand(command_context), pool_, query);
  records_.push_back({std::string(name), query});
  stage_open_ = true;
}

void NnStageProfiler::EndStage(VulkanBackend& backend, VulkanCommandContext& command_context) {
  if (!stage_open_) {
    throw std::logic_error("NnStageProfiler::EndStage: no open stage");
  }
  WriteTimestamp(*functions_, backend.BeginCommand(command_context), pool_,
                 records_.back().first_query + 1);
  stage_open_ = false;
}

void NnStageProfiler::Collect() {
  if (stage_open_) {
    throw std::logic_error("NnStageProfiler::Collect: a stage is open");
  }
  session_open_ = false;
  timings_.clear();
  if (records_.empty()) {
    return;
  }
  std::vector<std::uint64_t> values(records_.size() * 2);
  ThrowIfVulkanError(functions_->vkGetQueryPoolResults(
                         device_, pool_, 0, static_cast<std::uint32_t>(values.size()),
                         values.size() * sizeof(std::uint64_t), values.data(),
                         sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                     "vkGetQueryPoolResults");
  for (const auto& record : records_) {
    const std::uint64_t begin = values[record.first_query] & valid_mask_;
    const std::uint64_t end   = values[record.first_query + 1] & valid_mask_;
    const std::uint64_t ticks = (end - begin) & valid_mask_;
    const double        ms    = static_cast<double>(ticks) * period_ns_ * 1e-6;
    NnStageTiming*      entry = nullptr;
    for (auto& timing : timings_) {
      if (timing.name == record.name) {
        entry = &timing;
      }
    }
    if (entry == nullptr) {
      timings_.push_back({record.name, 0, 0.0});
      entry = &timings_.back();
    }
    ++entry->calls;
    entry->device_ms += ms;
  }
}

auto NnStageProfiler::TotalDeviceMs() const -> double {
  double total = 0.0;
  for (const auto& timing : timings_) {
    total += timing.device_ms;
  }
  return total;
}

auto NnStageProfiler::ToJsonObjectBody() const -> std::string {
  std::ostringstream out;
  out << std::setprecision(6) << "\"stages\":[";
  for (std::size_t i = 0; i < timings_.size(); ++i) {
    if (i != 0) {
      out << ',';
    }
    out << "{\"name\":";
    AppendJsonString(out, timings_[i].name);
    out << ",\"calls\":" << timings_[i].calls << ",\"device_ms\":" << timings_[i].device_ms << '}';
  }
  out << "],\"device_ms\":" << TotalDeviceMs();
  return out.str();
}

auto ActiveNnStageProfiler() noexcept -> NnStageProfiler* { return g_active_profiler; }

NnStageProfilerScope::NnStageProfilerScope(NnStageProfiler* profiler) noexcept
    : previous_(g_active_profiler) {
  g_active_profiler = profiler;
}

NnStageProfilerScope::~NnStageProfilerScope() { g_active_profiler = previous_; }

void BeginNnStage(std::string_view name, VulkanBackend& backend,
                  VulkanCommandContext& command_context) {
  if (g_active_profiler != nullptr) {
    g_active_profiler->BeginStage(name, backend, command_context);
  }
}

void EndNnStage(VulkanBackend& backend, VulkanCommandContext& command_context) {
  if (g_active_profiler != nullptr) {
    g_active_profiler->EndStage(backend, command_context);
  }
}

}  // namespace alcedo::vulkan::nn

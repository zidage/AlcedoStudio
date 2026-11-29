//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <volk.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"

namespace alcedo::vulkan::nn {

/// The device time of one named stage, summed over its calls.
struct NnStageTiming {
  std::string name;
  std::size_t calls     = 0;
  double      device_ms = 0.0;
};

/**
 * @brief GPU time of the stages of a forward pass from timestamp queries (plan #1036, phase VK15):
 * the Vulkan form of the `EventTimestamps` mode of `opencl::nn::DemosaicNetStageProfiler`.
 *
 * `BeginStage` and `EndStage` record a timestamp each into the open recording of the command
 * context (`VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT`: the time when every earlier command is
 * complete), so a stage is the GPU time from the end of the work before it to the end of its own
 * work. The profiler adds no submission and no wait: `Collect` reads the results after the caller
 * waited for the batch. The OpenCL `BoundaryDrain` mode has no Vulkan form; it measured host waits.
 *
 * One session holds at most `max_stages` stages. Not thread-safe; one render thread uses it.
 */
class NnStageProfiler {
 public:
  /// @throws std::runtime_error When the pipeline queue has no timestamps
  /// (`timestampValidBits` 0); `VulkanError` from the query pool.
  explicit NnStageProfiler(std::uint32_t max_stages = 256);
  ~NnStageProfiler();
  NnStageProfiler(const NnStageProfiler&)                                  = delete;
  auto               operator=(const NnStageProfiler&) -> NnStageProfiler& = delete;

  /// Records the reset of the queries into the open recording and clears the stage list.
  void               BeginSession(VulkanBackend& backend, VulkanCommandContext& command_context);
  /// @throws std::logic_error Without a session, inside a stage, or with no free query.
  void               BeginStage(std::string_view name, VulkanBackend& backend,
                                VulkanCommandContext& command_context);
  /// @throws std::logic_error Outside a stage.
  void               EndStage(VulkanBackend& backend, VulkanCommandContext& command_context);
  /**
   * @brief Reads the timestamps of the session (`VK_QUERY_RESULT_WAIT_BIT`) and sums them by stage
   * name, in the order of the first call. Ends the session.
   * @pre The caller waited for the batches that hold the stages.
   * @throws std::logic_error Inside a stage; `VulkanError` from the read.
   */
  void               Collect();

  [[nodiscard]] auto Timings() const -> const std::vector<NnStageTiming>& { return timings_; }
  /// The sum of the stage times.
  [[nodiscard]] auto TotalDeviceMs() const -> double;
  /// `"stages":[{"name":..,"calls":..,"device_ms":..},...],"device_ms":..` without braces.
  [[nodiscard]] auto ToJsonObjectBody() const -> std::string;

 private:
  struct StageRecord {
    std::string   name;
    std::uint32_t first_query = 0;
  };

  const VolkDeviceTable*     functions_;
  VkDevice                   device_;
  VkQueryPool                pool_         = VK_NULL_HANDLE;
  std::uint32_t              max_stages_   = 0;
  double                     period_ns_    = 1.0;
  std::uint64_t              valid_mask_   = 0;
  bool                       session_open_ = false;
  bool                       stage_open_   = false;
  std::vector<StageRecord>   records_;
  std::vector<NnStageTiming> timings_;
};

/// The profiler of the calling thread for the layer stages, or nullptr.
[[nodiscard]] auto ActiveNnStageProfiler() noexcept -> NnStageProfiler*;

/// Makes @p profiler the active profiler of the thread until the destruction.
class NnStageProfilerScope {
 public:
  explicit NnStageProfilerScope(NnStageProfiler* profiler) noexcept;
  ~NnStageProfilerScope();
  NnStageProfilerScope(const NnStageProfilerScope&)                    = delete;
  auto operator=(const NnStageProfilerScope&) -> NnStageProfilerScope& = delete;

 private:
  NnStageProfiler* previous_ = nullptr;
};

/// BeginStage / EndStage of the active profiler; nothing without one.
void BeginNnStage(std::string_view name, VulkanBackend& backend,
                  VulkanCommandContext& command_context);
void EndNnStage(VulkanBackend& backend, VulkanCommandContext& command_context);

}  // namespace alcedo::vulkan::nn

#endif  // HAVE_VULKAN

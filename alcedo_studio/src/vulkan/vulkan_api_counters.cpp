//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan/vulkan_api_counters.hpp"

#include <atomic>

namespace alcedo::vulkan {
namespace {

std::atomic<uint64_t> g_module_loads{0};
std::atomic<uint64_t> g_pipeline_creations{0};
std::atomic<uint64_t> g_pipeline_cache_hits{0};
std::atomic<uint64_t> g_dispatches{0};
std::atomic<uint64_t> g_upload_bytes{0};
std::atomic<uint64_t> g_download_bytes{0};
std::atomic<uint64_t> g_submits{0};
std::atomic<uint64_t> g_waits{0};
std::atomic<uint64_t> g_buffer_creations{0};
std::atomic<uint64_t> g_image_creations{0};
std::atomic<uint64_t> g_destroyed_resources{0};
std::atomic<uint64_t> g_buffer_bytes{0};
std::atomic<uint64_t> g_memory_allocations{0};
std::atomic<uint64_t> g_memory_bytes{0};
std::atomic<uint64_t> g_memory_frees{0};

void                  Add(std::atomic<uint64_t>& counter, uint64_t value) noexcept {
  counter.fetch_add(value, std::memory_order_relaxed);
}

auto Load(const std::atomic<uint64_t>& counter) noexcept -> uint64_t {
  return counter.load(std::memory_order_relaxed);
}

}  // namespace

auto ReadVulkanApiCounters() noexcept -> VulkanApiCounters {
  VulkanApiCounters counters;
  counters.module_loads        = Load(g_module_loads);
  counters.pipeline_creations  = Load(g_pipeline_creations);
  counters.pipeline_cache_hits = Load(g_pipeline_cache_hits);
  counters.dispatches          = Load(g_dispatches);
  counters.upload_bytes        = Load(g_upload_bytes);
  counters.download_bytes      = Load(g_download_bytes);
  counters.submits             = Load(g_submits);
  counters.waits               = Load(g_waits);
  counters.buffer_creations    = Load(g_buffer_creations);
  counters.image_creations     = Load(g_image_creations);
  counters.destroyed_resources = Load(g_destroyed_resources);
  counters.buffer_bytes        = Load(g_buffer_bytes);
  counters.memory_allocations  = Load(g_memory_allocations);
  counters.memory_bytes        = Load(g_memory_bytes);
  counters.memory_frees        = Load(g_memory_frees);
  return counters;
}

auto VulkanApiCounterDelta(const VulkanApiCounters& before, const VulkanApiCounters& after) noexcept
    -> VulkanApiCounters {
  VulkanApiCounters delta;
  delta.module_loads        = after.module_loads - before.module_loads;
  delta.pipeline_creations  = after.pipeline_creations - before.pipeline_creations;
  delta.pipeline_cache_hits = after.pipeline_cache_hits - before.pipeline_cache_hits;
  delta.dispatches          = after.dispatches - before.dispatches;
  delta.upload_bytes        = after.upload_bytes - before.upload_bytes;
  delta.download_bytes      = after.download_bytes - before.download_bytes;
  delta.submits             = after.submits - before.submits;
  delta.waits               = after.waits - before.waits;
  delta.buffer_creations    = after.buffer_creations - before.buffer_creations;
  delta.image_creations     = after.image_creations - before.image_creations;
  delta.destroyed_resources = after.destroyed_resources - before.destroyed_resources;
  delta.buffer_bytes        = after.buffer_bytes - before.buffer_bytes;
  delta.memory_allocations  = after.memory_allocations - before.memory_allocations;
  delta.memory_bytes        = after.memory_bytes - before.memory_bytes;
  delta.memory_frees        = after.memory_frees - before.memory_frees;
  return delta;
}

void NoteVulkanModuleLoad() noexcept { Add(g_module_loads, 1); }
void NoteVulkanPipelineCreation() noexcept { Add(g_pipeline_creations, 1); }
void NoteVulkanPipelineCacheHit() noexcept { Add(g_pipeline_cache_hits, 1); }
void NoteVulkanDispatch() noexcept { Add(g_dispatches, 1); }
void NoteVulkanUpload(uint64_t bytes) noexcept { Add(g_upload_bytes, bytes); }
void NoteVulkanDownload(uint64_t bytes) noexcept { Add(g_download_bytes, bytes); }
void NoteVulkanSubmit() noexcept { Add(g_submits, 1); }
void NoteVulkanWait() noexcept { Add(g_waits, 1); }
void NoteVulkanBufferCreation() noexcept { Add(g_buffer_creations, 1); }
void NoteVulkanImageCreation() noexcept { Add(g_image_creations, 1); }
void NoteVulkanResourceDestruction() noexcept { Add(g_destroyed_resources, 1); }
void NoteVulkanBufferBytes(uint64_t bytes) noexcept { Add(g_buffer_bytes, bytes); }
void NoteVulkanMemoryAllocation(uint64_t bytes) noexcept {
  Add(g_memory_allocations, 1);
  Add(g_memory_bytes, bytes);
}
void NoteVulkanMemoryFree() noexcept { Add(g_memory_frees, 1); }

}  // namespace alcedo::vulkan

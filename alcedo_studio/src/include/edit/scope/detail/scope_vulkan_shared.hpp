//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

// clang-format off
#include <volk.h>
#include <vma/vk_mem_alloc.h>
// clang-format on

#include <cstddef>
#include <cstring>
#include <memory>
#include <span>

#include "ui/edit_viewer/frame_sink.hpp"
#include "vulkan/vulkan_context.hpp"

namespace alcedo::scope::vulkan_detail {

/**
 * @brief The final display image of a Vulkan frame (`GpuBackend::Vulkan`, phase VK17).
 *
 * An RGBA32F image of the pipeline device in `VK_IMAGE_LAYOUT_GENERAL`. The producer submits the
 * commands that write it to the pipeline queue before it hands the frame over; the analyzer's
 * copy is a later submission of the same queue, and its first barrier covers those writes.
 * @ref keep_alive holds the owner of the image for the life of the frame view.
 */
struct VulkanImageResource {
  VkImage                     image  = VK_NULL_HANDLE;
  int                         width  = 0;
  int                         height = 0;
  FramePixelFormat            format = FramePixelFormat::RGBA32F;
  std::shared_ptr<const void> keep_alive;
};

/// The ready signal of a frame that the Vulkan analyzer staged: its slot.
struct VulkanStagedSignalResource {
  int slot_index = -1;
};

/**
 * @brief Host-visible memory with the counts of a completed scope submission (the histogram or
 * the waveform). `ReadScopeRenderSnapshot` copies them out with @ref Read.
 */
struct VulkanReadbackResource {
  VmaAllocator  allocator                                                  = VK_NULL_HANDLE;
  VkBuffer      buffer                                                     = VK_NULL_HANDLE;
  VmaAllocation allocation                                                 = VK_NULL_HANDLE;
  void*         mapped                                                     = nullptr;
  std::size_t   size_bytes                                                 = 0;
  /// Bytes of one waveform row (columns * 16); 0 for the histogram.
  std::size_t   row_bytes                                                  = 0;

  VulkanReadbackResource()                                                 = default;
  VulkanReadbackResource(const VulkanReadbackResource&)                    = delete;
  auto operator=(const VulkanReadbackResource&) -> VulkanReadbackResource& = delete;
  ~VulkanReadbackResource() {
    if (buffer == VK_NULL_HANDLE || !vulkan::VulkanContext::IsCreated()) {
      return;
    }
    // The probe host copies are device-address buffers: their memory waits for the queued work
    // of every render thread (#1397).
    auto& context = vulkan::VulkanContext::Instance();
    context.PipelineDeviceFunctions().vkDestroyBuffer(context.PipelineQueue().device, buffer,
                                                      nullptr);
    context.FreeMemoryAfterQueuedWork(allocation);
  }

  /// Copies the first @p out bytes. @return False when the memory is smaller.
  auto Read(std::span<std::byte> out) const -> bool {
    if (mapped == nullptr || out.size() > size_bytes) {
      return false;
    }
    if (vmaInvalidateAllocation(allocator, allocation, 0, out.size()) != VK_SUCCESS) {
      return false;
    }
    std::memcpy(out.data(), mapped, out.size());
    return true;
  }
};

}  // namespace alcedo::scope::vulkan_detail

#endif  // HAVE_VULKAN

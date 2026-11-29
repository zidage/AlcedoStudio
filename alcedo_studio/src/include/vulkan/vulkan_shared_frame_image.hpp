//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>

// clang-format off
#include <volk.h>
// clang-format on

#include "vulkan/vulkan_context.hpp"

namespace alcedo::vulkan {

/**
 * @brief One RGBA32F frame image of the editor viewport, as an image of the pipeline device and an
 * image of the display device on the same memory (plan section 4.2, phase VK18).
 *
 * The pipeline image has a dedicated allocation exported as
 * `VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT`; the display image has the same create info
 * and is bound to the imported memory (zero copy). The Win32 handle is closed after the import.
 * Both images have `TRANSFER_DST`, `TRANSFER_SRC`, and `SAMPLED` usage and start in
 * `VK_IMAGE_LAYOUT_UNDEFINED`.
 */
struct VulkanSharedFrameImage {
  VkImage        pipeline_image  = VK_NULL_HANDLE;
  VkDeviceMemory pipeline_memory = VK_NULL_HANDLE;
  VkImage        display_image   = VK_NULL_HANDLE;
  VkDeviceMemory display_memory  = VK_NULL_HANDLE;
  std::uint32_t  width           = 0;
  std::uint32_t  height          = 0;
  VkDeviceSize   bytes           = 0;
};

/**
 * @brief Creates a frame image of @p width x @p height on both devices of @p context.
 *
 * The pipeline allocation has memory priority 0.8 when the device has `VK_EXT_memory_priority`
 * (plan section 4.2: the frame image ring).
 * @pre `context.HasDisplayDevice()`.
 * @throws std::runtime_error Without a display device. @throws VulkanError When a Vulkan call
 *         fails; every object that the call created is destroyed.
 */
[[nodiscard]] auto CreateVulkanSharedFrameImage(VulkanContext& context, std::uint32_t width,
                                                std::uint32_t height) -> VulkanSharedFrameImage;

/// Destroys both images and both allocations of @p image. @pre Neither device uses them.
void DestroyVulkanSharedFrameImage(VulkanContext& context, VulkanSharedFrameImage& image) noexcept;

}  // namespace alcedo::vulkan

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
 * @brief One RGBA32F frame image of the editor viewport (plan section 4.2).
 *
 * Windows (phase VK18): an image of the pipeline device and an image of the display device on the
 * same memory. The pipeline image has a dedicated allocation exported as
 * `VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT`; the display image has the same create info
 * and is bound to the imported memory (zero copy). The Win32 handle is closed after the import.
 *
 * macOS (phase VK24): the pipeline image only, with a dedicated allocation, and its Metal texture
 * (`VK_EXT_metal_objects`), which Qt Quick on Metal imports (zero copy). @ref display_image and
 * @ref display_memory stay empty.
 *
 * The images have `TRANSFER_DST`, `TRANSFER_SRC`, and `SAMPLED` usage and start in
 * `VK_IMAGE_LAYOUT_UNDEFINED`.
 */
struct VulkanSharedFrameImage {
  VkImage        pipeline_image  = VK_NULL_HANDLE;
  VkDeviceMemory pipeline_memory = VK_NULL_HANDLE;
  VkImage        display_image   = VK_NULL_HANDLE;
  VkDeviceMemory display_memory  = VK_NULL_HANDLE;
  /// macOS: the `id<MTLTexture>` of @ref pipeline_image (not retained; valid with the image).
  void*          metal_texture   = nullptr;
  std::uint32_t  width           = 0;
  std::uint32_t  height          = 0;
  VkDeviceSize   bytes           = 0;
};

/**
 * @brief Creates a frame image of @p width x @p height for the editor display of @p context.
 *
 * The pipeline allocation has memory priority 0.8 when the device has `VK_EXT_memory_priority`
 * (plan section 4.2: the frame image ring).
 * @pre `context.HasEditorDisplay()`.
 * @throws std::runtime_error Without the editor display. @throws VulkanError When a Vulkan call
 *         fails; every object that the call created is destroyed.
 */
[[nodiscard]] auto CreateVulkanSharedFrameImage(VulkanContext& context, std::uint32_t width,
                                                std::uint32_t height) -> VulkanSharedFrameImage;

/**
 * @brief Creates a frame image of @p width x @p height on the pipeline device only, for a frame
 * target that no display reads: the headless automation host (#1292). The image has the usage and
 * the start layout of `CreateVulkanSharedFrameImage`, a dedicated device-local allocation, no
 * external memory, and no Metal texture. @ref VulkanSharedFrameImage::display_image stays empty.
 * The context needs no editor display.
 * @throws std::runtime_error For an empty size. @throws VulkanError When a Vulkan call fails;
 *         every object that the call created is destroyed.
 */
[[nodiscard]] auto CreateVulkanPipelineFrameImage(VulkanContext& context, std::uint32_t width,
                                                  std::uint32_t height) -> VulkanSharedFrameImage;

/// Destroys the images and the allocations of @p image. @pre No device and no Metal command
/// buffer uses them.
void DestroyVulkanSharedFrameImage(VulkanContext& context, VulkanSharedFrameImage& image) noexcept;

}  // namespace alcedo::vulkan

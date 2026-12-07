//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>

// clang-format off
#include <volk.h>
// clang-format on

namespace alcedo::vulkan {

/**
 * @brief The pipeline side of one writable frame target of the editor viewport (phase VK18).
 *
 * `FrameWriteMapping::image_array` of a `FrameWriteTargetType::VulkanImage` mapping points to it.
 * @ref image is the RGBA32F frame image of the pipeline device (`VulkanSharedFrameImage`). The
 * producer overwrites it completely: it moves it from `VK_IMAGE_LAYOUT_UNDEFINED` to a transfer
 * layout, copies the frame, and releases it to `VK_QUEUE_FAMILY_EXTERNAL` in
 * `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`, then waits for the submission (plan section 4.2).
 * The viewport owns the target; it stays valid while the producer has it mapped.
 */
struct VulkanPresentTarget {
  VkImage       image  = VK_NULL_HANDLE;
  std::uint32_t width  = 0;
  std::uint32_t height = 0;
};

}  // namespace alcedo::vulkan

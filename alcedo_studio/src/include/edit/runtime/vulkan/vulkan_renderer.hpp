//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include "edit/runtime/detail/renderer.inl.hpp"
#include "edit/runtime/renderer.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_frame_presenter.hpp"
#include "edit/runtime/vulkan/vulkan_pass_encoder.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/// The GPU DAG renderer of the Vulkan backend (#1036, phase VK17).
using VulkanRenderer = Renderer<VulkanBackend>;

}  // namespace alcedo

#endif  // HAVE_VULKAN

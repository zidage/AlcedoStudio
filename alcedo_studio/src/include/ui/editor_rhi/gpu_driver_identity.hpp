//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <string>

class QSettings;

namespace alcedo::editor_rhi {

// The identity of the GPU drivers of this computer: each hardware display adapter with its vendor
// id, device id, and user-mode driver version (Windows, DXGI), or the kernel version (macOS: the
// Metal and MoltenVK drivers come with the system). The query creates no Vulkan or Metal object.
// The saved pass of the Vulkan start check (#1302) holds it.
[[nodiscard]] auto CurrentGpuDriverIdentity() -> std::string;

// The version of this application build (ALCEDO_APP_VERSION).
[[nodiscard]] auto CurrentApplicationVersion() -> std::string;

// Removes the stored Vulkan start override of older versions (gpu/vulkanStartOverride/*, #1300).
// Vulkan is the only start backend (#1409), so no start reads it. Returns true when a stored
// override was removed.
auto RemoveRetiredVulkanStartOverride(QSettings& settings) -> bool;

// Removes the stored Vulkan session marker of older versions (gpu/vulkanSessionMarker/*, #1303).
// No start writes or reads it (#1410). Returns true when a stored marker was removed.
auto RemoveRetiredVulkanSessionKeys(QSettings& settings) -> bool;

// Removes the stored backend choice of Settings > Acceleration of older versions
// (gpu/acceleratorBackend, #1417). Vulkan is the only backend, so no start reads it. Returns true
// when a stored choice was removed.
auto RemoveRetiredBackendChoice(QSettings& settings) -> bool;

}  // namespace alcedo::editor_rhi

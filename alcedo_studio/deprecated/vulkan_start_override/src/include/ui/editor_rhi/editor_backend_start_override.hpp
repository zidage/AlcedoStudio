//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <optional>
#include <string>

#include "ui/editor_rhi/editor_backend.hpp"

class QSettings;

namespace alcedo::editor_rhi {

// The storage of the Vulkan start override (#1300) in the application settings, under
// gpu/vulkanStartOverride/. The GUI start, the headless host, and alcedo-cli sessions read it with
// ResolveVulkanStartOverrideForStart, so all of them use the same start rule.

// The stored override, or nullopt when none is stored. A stored override without a category is
// not an override.
[[nodiscard]] auto ReadVulkanStartOverride(QSettings& settings)
    -> std::optional<VulkanStartOverride>;
void WriteVulkanStartOverride(QSettings& settings, const VulkanStartOverride& value);
// Removes the stored override ("Try Vulkan Again", and an override that ended).
void ClearVulkanStartOverride(QSettings& settings);

// The identity of the GPU drivers of this computer: each hardware display adapter with its vendor
// id, device id, and user-mode driver version (Windows, DXGI), or the kernel version (macOS: the
// Metal and MoltenVK drivers come with the system). The query creates no Vulkan or Metal object.
[[nodiscard]] auto CurrentGpuDriverIdentity() -> std::string;

// The version of this application build (ALCEDO_APP_VERSION).
[[nodiscard]] auto CurrentApplicationVersion() -> std::string;

// The override of a start: the stored override, its state for the current driver identity and
// application version, and the removal of an override that ended.
struct VulkanStartOverrideResolution {
  VulkanStartOverrideState           state = VulkanStartOverrideState::None;
  std::optional<VulkanStartOverride> override_value;  // the stored value, also when it ended
  std::string                        driver_identity;  // of this start
  std::string                        app_version;      // of this start
};

// Reads the override, evaluates it for @p driver_identity and @p app_version, and removes it from
// @p settings when it ended. The caller logs the result (VulkanStartOverrideLogLine).
[[nodiscard]] auto ResolveVulkanStartOverride(QSettings& settings, const std::string& driver_identity,
                                              const std::string& app_version)
    -> VulkanStartOverrideResolution;

// ResolveVulkanStartOverride with CurrentGpuDriverIdentity() and CurrentApplicationVersion().
[[nodiscard]] auto ResolveVulkanStartOverrideForStart(QSettings& settings)
    -> VulkanStartOverrideResolution;

// The log line of a start with a stored override: `editor.backend.start_override state=<state>
// category=<token> driver="<identity>" stored_driver="<identity>" app=<version>
// stored_app=<version>`; empty when no override is stored.
[[nodiscard]] auto VulkanStartOverrideLogLine(const VulkanStartOverrideResolution& resolution)
    -> std::string;

}  // namespace alcedo::editor_rhi

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

namespace alcedo::editor_rhi {

// The editor has one backend: the Vulkan pipeline (#1408). Qt Quick displays its frames with
// Vulkan on Windows and Linux and with Metal on macOS (MoltenVK, phase VK24). Each start uses it;
// a start that fails reports the error and ends (#1409).

// The name of the Qt Quick graphics API of the editor windows: "Vulkan", or "Metal" on macOS.
[[nodiscard]] auto EditorQtGraphicsApiName() -> const char*;

// True in a build with Vulkan on Windows, Linux, or macOS.
[[nodiscard]] auto IsVulkanEditorAvailableInThisBuild() -> bool;

}  // namespace alcedo::editor_rhi

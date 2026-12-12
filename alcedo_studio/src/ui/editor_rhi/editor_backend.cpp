//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/editor_rhi/editor_backend.hpp"

namespace alcedo::editor_rhi {

auto EditorQtGraphicsApiName() -> const char* {
#if defined(__APPLE__)
  // Qt Quick displays the frames of the Vulkan pipeline with Metal (#1036, phase VK24).
  return "Metal";
#else
  return "Vulkan";
#endif
}

auto IsVulkanEditorAvailableInThisBuild() -> bool {
#if defined(HAVE_VULKAN) && (defined(_WIN32) || defined(__linux__) || defined(__APPLE__))
  return true;
#else
  return false;
#endif
}

}  // namespace alcedo::editor_rhi

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/edit_viewer/color_manager.hpp"

namespace alcedo {

auto ColorManager::ApplyWindowColorSpace(void* native_view_or_window,
                                         const ViewerDisplayConfig& config) -> bool {
  (void)native_view_or_window;
  (void)config;
  return false;
}

}  // namespace alcedo

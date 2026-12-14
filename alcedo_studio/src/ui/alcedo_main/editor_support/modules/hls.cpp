//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/editor_support/modules/hls.hpp"

#include <algorithm>

namespace alcedo::ui::hls {

auto DisplayQColor(const HlsRgb& srgb) -> QColor {
  return QColor::fromRgbF(std::clamp(srgb[0], 0.0f, 1.0f), std::clamp(srgb[1], 0.0f, 1.0f),
                          std::clamp(srgb[2], 0.0f, 1.0f));
}

}  // namespace alcedo::ui::hls

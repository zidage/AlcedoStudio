//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/viewport_photo_slots.hpp"

#include <algorithm>
#include <cmath>

namespace alcedo::editor_rhi {

auto ComputeViewportSlotRegions(QSize target_size, const ViewportSlotLayout& layout)
    -> std::vector<ViewportSlotRegion> {
  std::vector<ViewportSlotRegion> regions;
  const int                       width  = target_size.width();
  const int                       height = target_size.height();
  if (width <= 0 || height <= 0) {
    return regions;
  }
  const QRect whole(0, 0, width, height);
  if (layout.arrangement == ViewportSlotArrangement::Single) {
    regions.push_back({0, whole, whole});
    return regions;
  }
  const bool left_right  = layout.split == ViewportSlotSplit::LeftRight;
  const int  extent      = left_right ? width : height;
  const int  first_slot  = layout.swap ? 1 : 0;
  const int  second_slot = layout.swap ? 0 : 1;
  // The first part covers [0, cut) along the split axis, the second part [cut, extent).
  int        cut         = extent / 2;
  if (layout.arrangement == ViewportSlotArrangement::Divider) {
    const float position = std::isfinite(layout.divider_position)
                               ? std::clamp(layout.divider_position, 0.0f, 1.0f)
                               : 0.5f;
    cut = std::clamp(static_cast<int>(std::lround(static_cast<double>(position) * extent)), 0,
                     extent);
  }
  const QRect first = left_right ? QRect(0, 0, cut, height) : QRect(0, 0, width, cut);
  const QRect second =
      left_right ? QRect(cut, 0, width - cut, height) : QRect(0, cut, width, height - cut);
  const bool divider = layout.arrangement == ViewportSlotArrangement::Divider;
  if (!first.isEmpty()) {
    regions.push_back({first_slot, divider ? whole : first, first});
  }
  if (!second.isEmpty()) {
    regions.push_back({second_slot, divider ? whole : second, second});
  }
  return regions;
}

}  // namespace alcedo::editor_rhi

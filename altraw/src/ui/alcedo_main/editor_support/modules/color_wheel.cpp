//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/editor_support/modules/color_wheel.hpp"

namespace altraw::ui::color_wheel {

auto ClampDiscPoint(const QPointF& p) -> QPointF {
  const auto clamped =
      altraw::color_wheel::ClampDiscPoint(static_cast<float>(p.x()), static_cast<float>(p.y()));
  return QPointF(clamped[0], clamped[1]);
}

auto DiscToChannelStops(const QPointF& position, float strength) -> std::array<float, 3> {
  return altraw::color_wheel::DiscToChannelStops(static_cast<float>(position.x()),
                                                 static_cast<float>(position.y()), strength);
}

}  // namespace altraw::ui::color_wheel

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QColor>

#include "ui/alcedo_main/editor_support/modules/hls_math.hpp"

namespace alcedo::ui::hls {

auto CandidateColor(float hue_degrees) -> QColor;

}  // namespace alcedo::ui::hls

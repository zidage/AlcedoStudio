//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QColor>

#include "edit/operators/models/hls_band_display.hpp"
#include "ui/alcedo_main/editor_support/modules/hls_math.hpp"

namespace alcedo::ui::hls {

/// QColor of an encoded sRGB color of the HLS panel (`hls_band_display.hpp`).
auto DisplayQColor(const HlsRgb& srgb) -> QColor;

}  // namespace alcedo::ui::hls

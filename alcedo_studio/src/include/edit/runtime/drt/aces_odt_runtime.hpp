//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include "edit/operators/utils/color_utils.hpp"

namespace alcedo::odt_cpu {

auto ResolveACESODTRuntime(ColorUtils::ColorSpace limiting_space,
                           float peak_luminance) -> ColorUtils::ODTParams;

}  // namespace alcedo::odt_cpu

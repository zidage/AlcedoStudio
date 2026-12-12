//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace alcedo {

enum class ResizeDownsampleAlgorithm : uint8_t {
  Bilinear,
  Area,
};

}  // namespace alcedo

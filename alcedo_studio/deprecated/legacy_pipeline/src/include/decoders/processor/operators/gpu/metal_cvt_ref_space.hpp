//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_METAL

#include "image/metal_image.hpp"

namespace altraw {
namespace metal {
void ApplyInverseCamMul(MetalImage& img, const float* cam_mul);
}  // namespace metal
}  // namespace altraw

#endif

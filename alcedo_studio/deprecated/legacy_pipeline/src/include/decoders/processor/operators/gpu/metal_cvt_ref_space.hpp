//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_METAL

#include "image/metal_image.hpp"

namespace alcedo {
namespace metal {
void ApplyInverseCamMul(MetalImage& img, const float* cam_mul);
}  // namespace metal
}  // namespace alcedo

#endif

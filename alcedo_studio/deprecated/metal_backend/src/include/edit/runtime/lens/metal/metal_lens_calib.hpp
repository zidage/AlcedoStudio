//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_METAL

#include "edit/runtime/lens/lens_calib_runtime.hpp"

namespace alcedo::metal {
class MetalImage;

void ApplyLensCalibration(MetalImage& image, const LensCalibGpuParams& params);

}  // namespace alcedo::metal

#endif

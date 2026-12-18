//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_METAL

#include "edit/runtime/lens/lens_calib_runtime.hpp"

namespace altraw::metal {
class MetalImage;

void ApplyLensCalibration(MetalImage& image, const LensCalibGpuParams& params);

}  // namespace altraw::metal

#endif

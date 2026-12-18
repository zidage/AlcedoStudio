//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_OPENCL

#include "image/opencl_image.hpp"

namespace altraw {
namespace OpenCL {

void ApplyInverseCamMul(opencl::OpenClImage& img, const float* cam_mul);

}  // namespace OpenCL
}  // namespace altraw

#endif

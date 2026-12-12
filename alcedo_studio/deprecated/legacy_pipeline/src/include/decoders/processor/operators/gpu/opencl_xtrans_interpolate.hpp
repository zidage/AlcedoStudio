//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_OPENCL

#include "decoders/processor/raw_processor_pattern.hpp"
#include "image/opencl_image.hpp"

namespace alcedo {
namespace OpenCL {

void XTransToRGB_Ref(opencl::OpenClImage& image, const XTransPattern6x6& pattern, int passes);

}  // namespace OpenCL
}  // namespace alcedo

#endif

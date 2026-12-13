//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#ifdef HAVE_OPENCL

#include "edit/operators/GPU_kernels/opencl_param.hpp"

namespace alcedo::OpenCL::Pipeline {

static_assert(sizeof(OpenClFusedParams) > sizeof(OpenClToOutputParams));
static_assert(alignof(OpenClFusedParams) == alignof(float));

}  // namespace alcedo::OpenCL::Pipeline

#endif

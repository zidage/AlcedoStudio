//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_OPENCL

#include "edit/runtime/opencl/opencl_backend.hpp"
#include "edit/runtime/opencl/opencl_frame_presenter.hpp"
#include "edit/runtime/opencl/opencl_pass_encoder.hpp"
#include "edit/runtime/renderer.hpp"
#include "edit/runtime/detail/renderer.inl.hpp"

namespace alcedo {

using OpenClRenderer = Renderer<OpenClBackend>;

}  // namespace alcedo

#endif  // HAVE_OPENCL

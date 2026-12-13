//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

// CUDA-path compatibility aliases for the backend-neutral Neural tile planner.
// Prefer neural_tile_jobs.hpp for new OpenCL / shared code.

#include "decoders/processor/neural_tile_jobs.hpp"

namespace alcedo::detail {

using CudaTilePolicy = NeuralTilePolicy;
using CudaTileJob    = NeuralTileJob;

}  // namespace alcedo::detail

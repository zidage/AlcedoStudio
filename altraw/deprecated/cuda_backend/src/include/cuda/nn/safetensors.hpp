//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

// CUDA compatibility façade over backend-neutral host safetensors DTOs.
// Host parsing lives in altraw::nn; this header re-exports those types under
// altraw::cuda::nn and adds CUDA H2D upload helpers.

#include <cuda_runtime.h>

#include "cuda/nn/device_buffer.hpp"
#include "nn/safetensors.hpp"

namespace altraw::cuda::nn {

using SafetensorsTensor    = ::altraw::nn::SafetensorsTensor;
using SafetensorsTensorMap = ::altraw::nn::SafetensorsTensorMap;

using ::altraw::nn::LoadSafetensors;
using ::altraw::nn::RequireF32Tensor;
using ::altraw::nn::ShapesEqual;

// Thin H2D helpers for LoadWeightsImpl (stream-aware).
[[nodiscard]] auto UploadToDevice(const SafetensorsTensor& tensor, cudaStream_t stream = nullptr)
    -> DeviceBufferF32;

void UploadTo(DeviceBufferF32& dst, const SafetensorsTensor& tensor,
              cudaStream_t stream = nullptr);

}  // namespace altraw::cuda::nn

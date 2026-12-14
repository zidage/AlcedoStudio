//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdlib>

#include "utils/logging/log.hpp"

#define CUDA_CHECK(call)                                                                 \
  do {                                                                                   \
    cudaError_t err = call;                                                              \
    if (err != cudaSuccess) {                                                            \
      ALCEDO_LOG_ERROR(Gpu) << "CUDA error " << cudaGetErrorString(err) << " in " #call; \
      std::exit(EXIT_FAILURE);                                                           \
    }                                                                                    \
  } while (0)

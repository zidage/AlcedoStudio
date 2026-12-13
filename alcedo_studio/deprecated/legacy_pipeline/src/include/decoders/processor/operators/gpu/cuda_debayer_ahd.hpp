//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <opencv2/core.hpp>

#include "image/image_buffer.hpp"

namespace alcedo {
namespace CUDA {
void BayerRGGB2RGB_AHD(cv::cuda::GpuMat& image);
};
};  // namespace alcedo
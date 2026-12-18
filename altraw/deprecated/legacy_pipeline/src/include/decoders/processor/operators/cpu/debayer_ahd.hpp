//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <opencv2/core.hpp>

namespace altraw {
namespace CPU {
void BayerRGGB2RGB_AHD(cv::Mat& bayer);
};
};  // namespace altraw
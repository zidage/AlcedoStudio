//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <libraw/libraw.h>

#include <opencv2/core.hpp>

namespace alcedo {
namespace CPU {
void ToLinearRef(cv::Mat& img, LibRaw& raw_processor);
};
};  // namespace alcedo
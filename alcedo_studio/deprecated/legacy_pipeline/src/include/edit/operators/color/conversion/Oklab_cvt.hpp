//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once
#include <opencv2/core.hpp>
#include <opencv2/core/mat.hpp>

#include "edit/operators/op_kernel.hpp"

namespace OklabCvt {
/**
 * @brief A 3-channel vector to represent an Oklab color
 *
 */
struct Oklab {
  float l_, a_, b_;
};

Oklab     LinearRGB2Oklab(const cv::Vec3f& rgb);

cv::Vec3f Oklab2LinearRGB(const Oklab& lab);

Oklab     ACESRGB2Oklab(const cv::Vec3f& rgb);
cv::Vec3f Oklab2ACESRGB(const Oklab& lab);

Oklab     ACESRGB2Oklab(const alcedo::Pixel& pixel);
void      Oklab2ACESRGB(const Oklab& lab, alcedo::Pixel& pixel);
};  // namespace OklabCvt

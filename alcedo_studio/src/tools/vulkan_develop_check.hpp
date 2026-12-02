// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: GPL-3.0-only
// Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <string>

namespace alcedo::gpu_check {

/// The render of the Vulkan start check (#1302): the built-in 256 x 256 Bayer image through the
/// Develop pass with the LMMSE demosaic and highlight reconstruction, on the device of the
/// current VulkanContext. The result is read back and tested:
///
/// - each value of `develop.sensor_linear` is finite;
/// - the mean of each channel in the ramp area is within 10 % of the camera value of the image
///   (raw value over white level: the Develop output is before the white balance);
/// - the mean of each channel in the highlight band is within a factor of 2 of the camera value,
///   with the clipped samples at 1.
///
/// `ALCEDO_VULKAN_START_CHECK_TEST_FAULT=wrong_image` scales the read-back values by 0.5 before
/// the test, so the test fails.
///
/// @pre VulkanContext::Create has run.
/// @return A text with the measured means.
/// @throws std::runtime_error When a test fails, with the measured and the expected values.
auto RunVulkanDevelopCheck() -> std::string;

}  // namespace alcedo::gpu_check

#endif  // HAVE_VULKAN

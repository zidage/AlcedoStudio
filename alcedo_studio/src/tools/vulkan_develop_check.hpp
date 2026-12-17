// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

#include <string>

namespace alcedo::gpu_check {

/// The render of the Vulkan start check (#1302): the built-in 256 x 256 Bayer image through the
/// Develop pass with the LMMSE demosaic and highlight reconstruction, on the device of the
/// current VulkanContext. The result is read back for the log, not tested against a tolerance: a
/// driver that gives other values still starts the application, so the user can see the render.
///
/// The text names, for each channel, the mean of the ramp area and of the highlight band with the
/// camera value of the image (raw value over white level: the Develop output is before the white
/// balance; the clipped samples at 1), and the count of values that are not finite.
///
/// @pre VulkanContext::Create has run.
/// @return A text with the measured and the expected means.
/// @throws std::runtime_error When the Develop gives no output, or an output of another size.
auto RunVulkanDevelopCheck() -> std::string;

}  // namespace alcedo::gpu_check

#endif  // HAVE_VULKAN

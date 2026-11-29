//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <memory>

#include "edit/runtime/frame_presenter.hpp"
#include "edit/runtime/mask_coverage_display.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/**
 * @brief The host download of the Vulkan backend (#1036, phase VK17).
 *
 * The Vulkan backend serves export, thumbnails, tests, and `alcedo-cli` before the editor display
 * of phase VK18 (plan decision B7). `Present` and `PresentMaskCoverage` fail with a message that
 * names the phase: no other backend presents in place of Vulkan (decision B8).
 */
template <>
struct FramePresenter<VulkanBackend> {
  /// @throws std::runtime_error Always: the Vulkan editor display is phase VK18.
  static void Present(VulkanRenderDevice& device, const GraphValueId& output_id, IFrameSink& sink,
                      const FrameCompletionSubmission& submission,
                      const ViewerDisplayConfig&       display_config);
  /// @throws std::runtime_error Always: the Vulkan coverage display is phase VK18.
  static auto PresentMaskCoverage(VulkanRenderDevice&                             device,
                                  const MaskCoverageDisplayTarget<VulkanBackend>& target,
                                  const MaskCoveragePresentation&                 presentation,
                                  IMaskCoverageSink& sink) -> MaskCoveragePublication;
  /**
   * @brief Copies the RGBA32F image @p output_id to host memory.
   *
   * An export render divides the copy into bands of rows, each in a submission of its own
   * (`VulkanBackend::DownloadTexture2D`, plan section 4.2).
   * @throws std::runtime_error When the image is missing or is not RGBA32F, and the errors of
   *         the download.
   */
  static auto Download(VulkanRenderDevice& device, const GraphValueId& output_id)
      -> std::shared_ptr<ImageBuffer>;
};

}  // namespace alcedo

#endif  // HAVE_VULKAN

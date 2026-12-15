//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef HAVE_VULKAN

#include <memory>
#include <optional>

#include "edit/runtime/frame_presenter.hpp"
#include "edit/runtime/mask_coverage_display.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo {

/**
 * @brief The editor display and the host download of the Vulkan backend (#1036, phases VK17 and
 * VK18).
 *
 * `Present` and `PresentMaskCoverage` copy an RGBA32F image of the pipeline device into the frame
 * image of the viewport sink (`FrameWriteTargetType::VulkanImage`), release it to the display
 * device, and wait for the copy (plan section 4.2). A sink of another target type is an error: no
 * other backend presents in place of Vulkan (decision B8).
 */
template <>
struct FramePresenter<VulkanBackend> {
  /**
   * @brief Presents the DRT output @p output_id, or its @p region, to @p sink and hands the frame
   *        to the scope tap.
   * @throws std::runtime_error When the output is missing or not RGBA32F, when the sink gives no
   *         Vulkan frame image (a suspended viewport gives the presentation suspended message),
   *         and the errors of the copy.
   */
  static void Present(VulkanRenderDevice& device, const GraphValueId& output_id, IFrameSink& sink,
                      const FrameCompletionSubmission& submission,
                      const ViewerDisplayConfig&       display_config,
                      const std::optional<RectI>&      region = std::nullopt);
  /// Copies a written coverage display target, or its @p region, into the coverage channel of
  /// @p sink (SM8.5).
  /// @throws std::runtime_error When the channel gives no Vulkan frame image of the target size.
  static auto PresentMaskCoverage(VulkanRenderDevice&                             device,
                                  const MaskCoverageDisplayTarget<VulkanBackend>& target,
                                  const MaskCoveragePresentation&                 presentation,
                                  IMaskCoverageSink&                              sink,
                                  const std::optional<RectI>& region = std::nullopt)
      -> MaskCoveragePublication;
  /**
   * @brief Copies the RGBA32F image @p output_id, or its @p region, to host memory.
   *
   * An export render divides the copy into bands of rows, each in a submission of its own
   * (`VulkanBackend::DownloadTexture2D`, plan section 4.2).
   * @throws std::runtime_error When the image is missing or is not RGBA32F, and the errors of
   *         the download.
   */
  static auto Download(VulkanRenderDevice& device, const GraphValueId& output_id,
                       const std::optional<RectI>& region = std::nullopt)
      -> std::shared_ptr<ImageBuffer>;
};

}  // namespace alcedo

#endif  // HAVE_VULKAN

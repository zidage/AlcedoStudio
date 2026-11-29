//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_frame_presenter.hpp"

#include <memory>
#include <opencv2/core.hpp>
#include <span>
#include <stdexcept>

#include "image/image_buffer.hpp"

namespace alcedo {

void FramePresenter<VulkanBackend>::Present(VulkanRenderDevice&, const GraphValueId&, IFrameSink&,
                                            const FrameCompletionSubmission&,
                                            const ViewerDisplayConfig&) {
  throw std::runtime_error(
      "VulkanRenderer: the editor display of the Vulkan backend is not available before phase "
      "VK18; use the host download");
}

auto FramePresenter<VulkanBackend>::PresentMaskCoverage(
    VulkanRenderDevice&, const MaskCoverageDisplayTarget<VulkanBackend>&,
    const MaskCoveragePresentation&, IMaskCoverageSink&) -> MaskCoveragePublication {
  throw std::runtime_error(
      "Mask coverage display: the Vulkan backend has no coverage display before phase VK18");
}

auto FramePresenter<VulkanBackend>::Download(VulkanRenderDevice& device,
                                             const GraphValueId& output_id)
    -> std::shared_ptr<ImageBuffer> {
  auto* lease = device.Workspace().Images().Find(output_id);
  if (lease == nullptr || lease->Empty()) {
    throw std::runtime_error("VulkanRenderer: cannot download a missing DRT output");
  }
  const auto& texture = lease->Texture();
  if (texture.Format() != TextureFormat::Rgba32f) {
    throw std::runtime_error("VulkanRenderer: the DRT output is not an RGBA32F image");
  }
  cv::Mat pixels(static_cast<int>(texture.Height()), static_cast<int>(texture.Width()), CV_32FC4);
  const auto bytes = std::span<std::byte>{reinterpret_cast<std::byte*>(pixels.data),
                                          pixels.total() * pixels.elemSize()};
  device.Workspace().Device().DownloadTexture2D(texture, bytes, device.CommandContext());
  return std::make_shared<ImageBuffer>(std::move(pixels));
}

}  // namespace alcedo

#endif  // HAVE_VULKAN

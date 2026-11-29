//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_frame_presenter.hpp"

#include <memory>
#include <opencv2/core.hpp>
#include <span>
#include <stdexcept>
#include <string>

#include "edit/scope/detail/scope_vulkan_shared.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "image/image_buffer.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "vulkan/vulkan_present_target.hpp"

namespace alcedo {

namespace {

/// The frame image of @p mapping, or null when the mapping is not a Vulkan frame image.
auto VulkanTargetOf(const FrameWriteMapping& mapping) -> const vulkan::VulkanPresentTarget* {
  if (mapping.pixel_format != FramePixelFormat::RGBA32F ||
      mapping.memory_domain != FrameMemoryDomain::VulkanDevice ||
      mapping.target_type != FrameWriteTargetType::VulkanImage || mapping.image_array == nullptr) {
    return nullptr;
  }
  return static_cast<const vulkan::VulkanPresentTarget*>(mapping.image_array);
}

}  // namespace

void FramePresenter<VulkanBackend>::Present(VulkanRenderDevice& device,
                                            const GraphValueId& output_id, IFrameSink& sink,
                                            const FrameCompletionSubmission& submission,
                                            const ViewerDisplayConfig&       display_config) {
  auto* lease = device.Workspace().Images().Find(output_id);
  if (lease == nullptr || lease->Empty()) {
    throw std::runtime_error("VulkanRenderer: DRT output is missing");
  }
  const auto& texture = lease->Texture();
  if (texture.Format() != TextureFormat::Rgba32f) {
    throw std::runtime_error("VulkanRenderer: DRT output is not an RGBA32F image");
  }
  const int width  = static_cast<int>(texture.Width());
  const int height = static_cast<int>(texture.Height());
  diag::PreviewPerformance::NoteSinkSubmit(submission.metadata.presentation_request_id);
  sink.BindFrameSubmission(submission);
  sink.EnsureSize(width, height);

  bool resource_mapped = false;
  try {
    const auto mapping = sink.MapResourceForWrite(FrameMemoryDomain::VulkanDevice);
    resource_mapped    = true;
    if (!mapping && mapping.presentation_suspended) {
      throw std::runtime_error(std::string(kPresentationSuspendedMessage) +
                               "VulkanRenderer: the viewport is minimized or hidden");
    }
    const auto* target = mapping ? VulkanTargetOf(mapping) : nullptr;
    if (target == nullptr) {
      throw std::runtime_error("VulkanRenderer: sink did not provide a Vulkan RGBA32F frame image");
    }
    device.Workspace().Device().PresentTexture2D(texture, target->image, target->width,
                                                 target->height, device.CommandContext());
    sink.UnmapResource();
    resource_mapped = false;

    // The scope tap stages its own copy at once (FinalDisplayFrameTapSink::SubmitFinalDisplayFrame)
    // on the pipeline queue, after the present copy and while the DRT output is unchanged.
    auto image      = std::make_shared<scope::vulkan_detail::VulkanImageResource>();
    image->image    = texture.Native();
    image->width    = width;
    image->height   = height;
    image->format   = FramePixelFormat::RGBA32F;
    SharedGpuImageHandle image_handle;
    image_handle.backend       = GpuBackend::Vulkan;
    image_handle.resource      = std::shared_ptr<void>(image, image.get());
    image_handle.width         = width;
    image_handle.height        = height;
    image_handle.format        = FramePixelFormat::RGBA32F;
    image_handle.resource_type = FrameWriteTargetType::VulkanImage;
    sink.SubmitFinalDisplayFrame(
        FinalDisplayFrameView{image_handle, width, height, FramePixelFormat::RGBA32F,
                              display_config, AnalysisDomain::DisplayEncoded, GpuSignalHandle{}, 0,
                              0, 0, submission.metadata.presentation_request_id});
    sink.NotifyFrameReady(submission);
  } catch (...) {
    if (resource_mapped) {
      try {
        sink.UnmapResource();
      } catch (...) {
      }
    }
    throw;
  }
}

auto FramePresenter<VulkanBackend>::PresentMaskCoverage(
    VulkanRenderDevice& device, const MaskCoverageDisplayTarget<VulkanBackend>& target,
    const MaskCoveragePresentation& presentation, IMaskCoverageSink& sink)
    -> MaskCoveragePublication {
  const auto& texture = target.texture;
  const auto  mapping =
      sink.MapCoverageTarget(presentation, static_cast<int>(texture.Width()),
                             static_cast<int>(texture.Height()), FrameMemoryDomain::VulkanDevice);
  if (!mapping) {
    if (mapping.image_changed) {
      return MaskCoveragePublication::DiscardedForImageChange;
    }
    if (mapping.presentation_suspended) {
      throw std::runtime_error(std::string(kPresentationSuspendedMessage) +
                               "Mask coverage display: the viewport is minimized or hidden");
    }
    throw std::runtime_error("Mask coverage display: the coverage channel has no writable target");
  }
  try {
    const auto* frame = VulkanTargetOf(mapping);
    if (frame == nullptr) {
      throw std::runtime_error("Mask coverage display: the target is not a Vulkan RGBA32F image");
    }
    device.Workspace().Device().PresentTexture2D(texture, frame->image, frame->width, frame->height,
                                                 device.CommandContext());
    sink.UnmapCoverageTarget();
  } catch (...) {
    sink.AbandonCoverageTarget();
    throw;
  }
  return sink.PublishCoverage();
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

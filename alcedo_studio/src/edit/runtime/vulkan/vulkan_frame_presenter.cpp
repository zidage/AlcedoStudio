//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#ifdef HAVE_VULKAN

#include "edit/runtime/vulkan/vulkan_frame_presenter.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <opencv2/core.hpp>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>

#include "edit/scope/detail/scope_vulkan_shared.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "image/image_buffer.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "utils/logging/log.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan/vulkan_context.hpp"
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

/**
 * @brief @p texture, or a copy of its @p region in a texture of the workspace pool held by
 *        @p crop, when the region is a part of it (#1492).
 *
 * The copy is recorded into the open recording; the present or download that follows submits it.
 * @p texture_of gives the source texture. It is called again after the pool acquisition, which can
 * move the textures of the pool.
 */
template <class TextureOf>
auto RegionTexture(VulkanRenderDevice& device, TextureOf&& texture_of,
                   const std::optional<RectI>& region, ResourceLease<VulkanBackend>& crop)
    -> const VulkanBackend::Texture2D& {
  const auto& whole  = texture_of();
  const auto  width  = whole.Width();
  const auto  height = whole.Height();
  const auto  format = whole.Format();
  if (!region.has_value() ||
      (region->x == 0 && region->y == 0 && static_cast<std::uint32_t>(region->width) == width &&
       static_cast<std::uint32_t>(region->height) == height)) {
    return whole;
  }
  if (region->width <= 0 || region->height <= 0) {
    throw std::runtime_error("VulkanRenderer: the output region is empty");
  }
  crop =
      device.Workspace().Textures().Acquire({static_cast<std::uint32_t>(region->width),
                                             static_cast<std::uint32_t>(region->height), format});
  device.Workspace().Device().CopyTexture2DRegion(texture_of(), *region, crop.Texture(),
                                                  device.CommandContext());
  return crop.Texture();
}

}  // namespace

void FramePresenter<VulkanBackend>::Present(VulkanRenderDevice& device,
                                            const GraphValueId& output_id, IFrameSink& sink,
                                            const FrameCompletionSubmission& submission,
                                            const ViewerDisplayConfig&       display_config,
                                            const std::optional<RectI>&      region) {
  auto* lease = device.Workspace().Images().Find(output_id);
  if (lease == nullptr || lease->Empty()) {
    throw std::runtime_error("VulkanRenderer: DRT output is missing");
  }
  ResourceLease<VulkanBackend> crop;
  const auto&                  texture =
      RegionTexture(device, [lease]() -> const auto& { return lease->Texture(); }, region, crop);
  if (texture.Format() != TextureFormat::Rgba32f) {
    throw std::runtime_error("VulkanRenderer: DRT output is not an RGBA32F image");
  }
  const int width  = static_cast<int>(texture.Width());
  const int height = static_cast<int>(texture.Height());
  auto&      context        = device.CommandContext();
  const auto timing_request = context.PreviewTimingRequest();
  const auto now            = [timing_request] {
    return timing_request != 0 ? diag::PreviewPerformance::NowNs() : 0;
  };
  diag::PreviewPerformance::NoteSinkSubmit(submission.metadata.presentation_request_id);
  const auto size_start = now();
  sink.BindFrameSubmission(submission);
  sink.EnsureSize(width, height);

  bool resource_mapped = false;
  try {
    const auto map_start = now();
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
    const auto present_start = now();
    device.Workspace().Device().PresentTexture2D(texture, target->image, target->width,
                                                 target->height, context);
    const auto copy_complete = now();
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
    const auto ready = now();
    sink.NotifyFrameReady(submission);
    if (timing_request != 0) {
      const auto&        gpu = context.PreviewTimings();
      std::ostringstream line;
      line << "vulkan.preview request=" << timing_request << " size=" << width << 'x' << height
           << " size_ms=" << (map_start - size_start) * 1.0e-6
           << " map_ms=" << (present_start - map_start) * 1.0e-6
           << " copy_wait_ms=" << (copy_complete - present_start) * 1.0e-6
           << " pipeline_gpu_ms=" << gpu.pipeline_ms << " pipeline_batches=" << gpu.pipeline_batches
           << " copy_gpu_ms=" << gpu.display_copy_ms << " copy_batches=" << gpu.display_copy_batches
           << " unmap_scope_ms=" << (ready - copy_complete) * 1.0e-6;
      // Host timeline of the request from the submission of the render (#1269): when the GPU
      // starts and ends each batch, and when the fence wait returns.
      if (gpu.pipeline_submit_ns != 0 && gpu.copy_submit_ns != 0) {
        const auto at = [&](std::int64_t ns) { return (ns - gpu.pipeline_submit_ns) * 1.0e-6; };
        line << " t_pipe_start=" << at(gpu.pipeline_start_ns)
             << " t_pipe_end=" << at(gpu.pipeline_end_ns)
             << " t_copy_submit=" << at(gpu.copy_submit_ns)
             << " t_copy_start=" << at(gpu.copy_start_ns) << " t_copy_end=" << at(gpu.copy_end_ns)
             << " t_wait_return=" << at(gpu.wait_return_ns);
        // Batches of any context that held the queue between the submission and the start.
        const auto ahead = vulkan::VulkanContext::Instance().QueueBatchesBetween(
            gpu.pipeline_submit_ns, gpu.pipeline_start_ns);
        double ahead_ms = 0.0;
        for (const auto& batch : ahead) {
          ahead_ms += (std::min(batch.end_ns, gpu.pipeline_start_ns) -
                       std::max(batch.start_ns, gpu.pipeline_submit_ns)) *
                      1.0e-6;
        }
        line << " ahead_n=" << ahead.size() << " ahead_ms=" << ahead_ms << " ahead=";
        for (std::size_t i = 0; i < ahead.size() && i < 6; ++i) {
          line << (i == 0 ? "" : ",") << ahead[i].source << '@' << at(ahead[i].submit_ns) << '/'
               << at(ahead[i].start_ns) << '-' << at(ahead[i].end_ns);
        }
      }
      // Vulkan API work of the process since the previous preview line.
      thread_local vulkan::VulkanApiCounters last_counters = vulkan::ReadVulkanApiCounters();
      const auto                             counters      = vulkan::ReadVulkanApiCounters();
      const auto delta = vulkan::VulkanApiCounterDelta(last_counters, counters);
      last_counters    = counters;
      line << " api_submits=" << delta.submits << " api_waits=" << delta.waits
           << " api_buffers=" << delta.buffer_creations << " api_images=" << delta.image_creations
           << " api_destroyed=" << delta.destroyed_resources
           << " api_upload_kb=" << delta.upload_bytes / 1024
           << " api_download_kb=" << delta.download_bytes / 1024
           << " api_pipelines=" << delta.pipeline_creations
           << " api_buffer_kb=" << delta.buffer_bytes / 1024
           << " api_mem_allocs=" << delta.memory_allocations
           << " api_mem_kb=" << delta.memory_bytes / 1024
           << " api_mem_frees=" << delta.memory_frees;
      ALCEDO_LOG_INFO(Gpu) << line.str();
      context.SetPreviewTimingRequest(0);
    }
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
    const MaskCoveragePresentation& presentation, IMaskCoverageSink& sink,
    const std::optional<RectI>& region) -> MaskCoveragePublication {
  ResourceLease<VulkanBackend> crop;
  const auto&                  texture =
      RegionTexture(device, [&target]() -> const auto& { return target.texture; }, region, crop);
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

auto FramePresenter<VulkanBackend>::Download(VulkanRenderDevice&         device,
                                             const GraphValueId&         output_id,
                                             const std::optional<RectI>& region)
    -> std::shared_ptr<ImageBuffer> {
  auto* lease = device.Workspace().Images().Find(output_id);
  if (lease == nullptr || lease->Empty()) {
    throw std::runtime_error("VulkanRenderer: cannot download a missing DRT output");
  }
  ResourceLease<VulkanBackend> crop;
  const auto&                  texture =
      RegionTexture(device, [lease]() -> const auto& { return lease->Texture(); }, region, crop);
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

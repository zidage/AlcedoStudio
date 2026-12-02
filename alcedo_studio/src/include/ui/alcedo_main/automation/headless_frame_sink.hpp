//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "ui/edit_viewer/frame_sink.hpp"

#ifdef HAVE_OPENCL
#include <CL/cl.h>
#endif

#ifdef HAVE_VULKAN
#include "vulkan/vulkan_present_target.hpp"
#include "vulkan/vulkan_shared_frame_image.hpp"
#endif

namespace alcedo::automation {

/// Presentation target of the headless host. It replaces the QML viewport so that the editor
/// session can present frames and reach Interactive without a window.
///
/// CUDA writes the frame into a host-visible RGBA32F buffer. OpenCL writes into an OpenCL
/// RGBA32F image of the active OpenCL context. Vulkan writes into an RGBA32F frame image of the
/// pipeline device (`CreateVulkanPipelineFrameImage`, #1292). Metal hands over its texture through
/// `SubmitMetalFrame`, which the sink does not keep. Render workers call the sink; the GUI
/// thread reads the size and the frame count. A mutex guards the buffers.
class HeadlessFrameSink final : public IFrameSink {
 public:
  HeadlessFrameSink() = default;
  ~HeadlessFrameSink() override;

  HeadlessFrameSink(const HeadlessFrameSink&)                    = delete;
  auto operator=(const HeadlessFrameSink&) -> HeadlessFrameSink& = delete;

  void EnsureSize(int width, int height) override;
  /// `CudaDevice` and `HostVisible` get the host buffer. `OpenClDevice` gets the OpenCL image.
  /// `VulkanDevice` gets the Vulkan frame image (`FrameWriteTargetType::VulkanImage`). An empty
  /// mapping means that the sink cannot serve the domain; the renderer then fails with its own
  /// error.
  auto MapResourceForWrite(FrameMemoryDomain preferred_domain = FrameMemoryDomain::CudaDevice)
      -> FrameWriteMapping override;
  void               UnmapResource() override {}
  void               NotifyFrameReady(const FrameCompletionSubmission& submission) override;

  [[nodiscard]] auto GetWidth() const -> int override;
  [[nodiscard]] auto GetHeight() const -> int override;

  /// Source size of the last presented frame in reference pixels (the
  /// `full_reference_extent` of its geometry). Empty before a frame with geometry arrives.
  [[nodiscard]] auto presented_source_extent() const -> Extent2D;

  /// Number of frames that the renderer completed into this sink.
  [[nodiscard]] auto ready_frame_count() const -> std::uint64_t {
    return ready_frame_count_.load(std::memory_order_acquire);
  }

 private:
  void               ReleaseOpenClImage();
  void               ReleaseVulkanImage();

  mutable std::mutex mutex_;
  int                width_  = 0;
  int                height_ = 0;
  std::vector<float> host_pixels_;
  Extent2D           presented_source_extent_{};
#ifdef HAVE_OPENCL
  cl_mem opencl_image_ = nullptr;
#endif
#ifdef HAVE_VULKAN
  /// The frame image and the target that a `VulkanDevice` mapping points to. The present copy
  /// waits for its submission, so the image is free when the size changes.
  vulkan::VulkanSharedFrameImage vulkan_image_;
  vulkan::VulkanPresentTarget    vulkan_target_;
#endif
  std::atomic<std::uint64_t> ready_frame_count_ = 0;
};

}  // namespace alcedo::automation

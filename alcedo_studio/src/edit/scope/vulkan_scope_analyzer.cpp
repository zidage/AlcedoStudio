//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The scope analyzer of the Vulkan backend (#1036, phase VK17): the histogram and the waveform of
// the final display image, the form of opencl_scope_analyzer.cpp. The analyzer has its own
// VulkanBackend and command context on the pipeline device. StageFrame copies the frame into an
// image of a slot and waits for the copy, as the OpenCL analyzer does; SubmitFrame clears the
// counts, runs the two kernels of the group `scope`, copies the counts to host-visible memory, and
// waits. The kernels read a sample of every `analysis_downsample` texels, so the wait is short.
// The Overview of the Navigator card (#1379) is a third kernel on the same staged image; its
// packed RGBA8 pixels go to host-visible memory with the counts. The RGB Parade card's counts
// (#1379) come from a fourth kernel, in the cell layout of the waveform, and the Vectorscope
// card's Cb, Cr counts from a fifth, with the luma weights of the frame's display primaries.
// SampleProbes (#1388) runs a sixth kernel on the staged image of a slot, apart from the
// analysis: the 3 x 3 mean around each color probe point, read back at once.

#ifdef HAVE_VULKAN

// clang-format off
#include <volk.h>
#include <vma/vk_mem_alloc.h>
// clang-format on

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_command_context.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "edit/scope/detail/scope_vulkan_shared.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_result.hpp"
#include "vulkan/vulkan_scope_kernels.hpp"

namespace alcedo {
namespace {

using scope::vulkan_detail::VulkanImageResource;
using scope::vulkan_detail::VulkanReadbackResource;
using scope::vulkan_detail::VulkanStagedSignalResource;
namespace kernels                = vulkan::scope_kernels;

constexpr int    kScopeSlotCount = 3;
constexpr size_t kCellBytes      = sizeof(std::uint32_t) * 4U;

auto             HasScopeEnabled(const ScopeRequest& request, ScopeType type) -> bool {
  return (request.enabled_mask & static_cast<uint32_t>(type)) != 0U;
}

auto ClampPositive(int value, int fallback) -> int { return value > 0 ? value : fallback; }

/// Host-visible memory of @p bytes that a transfer writes.
auto CreateReadback(std::size_t bytes, std::size_t row_bytes)
    -> std::shared_ptr<VulkanReadbackResource> {
  auto readback       = std::make_shared<VulkanReadbackResource>();
  readback->allocator = vulkan::VulkanContext::Instance().PipelineAllocator();
  VkBufferCreateInfo buffer_info{};
  buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  buffer_info.size  = bytes;
  buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo allocation_info{};
  allocation_info.usage = VMA_MEMORY_USAGE_AUTO;
  allocation_info.flags =
      VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
  VmaAllocationInfo info{};
  vulkan::ThrowIfVulkanError(vmaCreateBuffer(readback->allocator, &buffer_info, &allocation_info,
                                             &readback->buffer, &readback->allocation, &info),
                             "vmaCreateBuffer(scope readback)");
  readback->mapped     = info.pMappedData;
  readback->size_bytes = bytes;
  readback->row_bytes  = row_bytes;
  return readback;
}

struct ScopeSlot {
  VulkanBackend::Texture2D                    staged;
  VulkanBackend::Buffer                       histogram;
  VulkanBackend::Buffer                       waveform;
  VulkanBackend::Buffer                       overview;
  VulkanBackend::Buffer                       parade;
  VulkanBackend::Buffer                       vectorscope;
  std::shared_ptr<VulkanReadbackResource>     histogram_readback;
  std::shared_ptr<VulkanReadbackResource>     waveform_readback;
  std::shared_ptr<VulkanReadbackResource>     overview_readback;
  std::shared_ptr<VulkanReadbackResource>     parade_readback;
  std::shared_ptr<VulkanReadbackResource>     vectorscope_readback;
  std::shared_ptr<VulkanImageResource>        staged_resource;
  std::shared_ptr<VulkanStagedSignalResource> ready;
  int                                         histogram_bins     = 0;
  int                                         waveform_width     = 0;
  int                                         waveform_height    = 0;
  int                                         overview_width     = 0;
  int                                         overview_height    = 0;
  int                                         parade_width       = 0;
  int                                         parade_height      = 0;
  int                                         vectorscope_size   = 0;
  ScopeVectorscopeLuma                        vectorscope_luma   = {};
  uint64_t                                   generation         = 0;
  uint64_t                                    image_identity     = 0;
  uint64_t                                    session_epoch      = 0;
  uint64_t                                    display_generation = 0;

  enum class Phase { Idle, Staged, Done };
  Phase phase = Phase::Idle;

  void  Reset() {
    staged.Reset();
    histogram.Reset();
    waveform.Reset();
    overview.Reset();
    parade.Reset();
    vectorscope.Reset();
    histogram_readback.reset();
    waveform_readback.reset();
    overview_readback.reset();
    parade_readback.reset();
    vectorscope_readback.reset();
    staged_resource.reset();
    ready.reset();
    histogram_bins   = 0;
    waveform_width   = 0;
    waveform_height  = 0;
    overview_width   = 0;
    overview_height  = 0;
    parade_width     = 0;
    parade_height    = 0;
    vectorscope_size = 0;
    vectorscope_luma = {};
    generation       = 0;
    phase           = Phase::Idle;
  }
};

class VulkanScopeAnalyzerImpl final : public IScopeAnalyzer {
 public:
  ~VulkanScopeAnalyzerImpl() override { ReleaseResources(); }

  [[nodiscard]] auto SupportedScopeMask() const -> uint32_t override {
    return kBaseScopeMask | static_cast<uint32_t>(ScopeType::Overview) |
           static_cast<uint32_t>(ScopeType::RgbParade) |
           static_cast<uint32_t>(ScopeType::Vectorscope);
  }

  auto StageFrame(const FinalDisplayFrameView& frame, const ScopeRequest& request)
      -> FinalDisplayFrameView override {
    if (!frame || frame.image.backend != GpuBackend::Vulkan) {
      return frame;
    }
    // An empty mask still stages: the tap stages for the color probe too (#1388).
    if (frame.format != FramePixelFormat::RGBA32F) {
      return {};
    }
    const auto* source = static_cast<const VulkanImageResource*>(frame.image.resource.get());
    if (source == nullptr || source->image == VK_NULL_HANDLE ||
        source->format != FramePixelFormat::RGBA32F) {
      return {};
    }
    const auto now        = std::chrono::steady_clock::now();
    const int  target_fps = std::max(0, request.target_fps);
    if (target_fps > 0 && last_stage_time_.time_since_epoch().count() != 0 &&
        (now - last_stage_time_) < std::chrono::milliseconds(1000 / target_fps)) {
      return {};
    }
    const int width  = ClampPositive(frame.width, source->width);
    const int height = ClampPositive(frame.height, source->height);
    if (width <= 0 || height <= 0 || width > source->width || height > source->height) {
      return {};
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureDevice()) {
      return {};
    }
    ReclaimConsumedSlots();
    ScopeSlot* slot = AcquireIdleSlot();
    if (slot == nullptr) {
      return {};
    }
    EnsureStagedImage(*slot, width, height);
    CopyIntoSlot(*slot, *source, width, height);

    slot->ready                  = std::make_shared<VulkanStagedSignalResource>();
    slot->ready->slot_index      = static_cast<int>(slot - &slots_[0]);
    slot->image_identity         = frame.image_identity;
    slot->session_epoch          = frame.session_epoch;
    slot->display_generation     = frame.display_generation;
    slot->generation             = next_generation_++;
    slot->phase                  = ScopeSlot::Phase::Staged;
    last_stage_time_             = now;

    FinalDisplayFrameView staged = frame;
    staged.image                 = SharedGpuImageHandle{
        GpuBackend::Vulkan,
        std::shared_ptr<void>(slot->staged_resource, slot->staged_resource.get()),
        width,
        height,
        0,
        FramePixelFormat::RGBA32F,
        FrameWriteTargetType::LinearBuffer};
    staged.ready_signal = GpuSignalHandle{GpuBackend::Vulkan, slot->ready};
    staged.width        = width;
    staged.height       = height;
    return staged;
  }

  void SubmitFrame(const FinalDisplayFrameView& frame, const ScopeRequest& request) override {
    const bool histogram_enabled = HasScopeEnabled(request, ScopeType::Histogram);
    const bool waveform_enabled  = HasScopeEnabled(request, ScopeType::Waveform);
    const bool overview_enabled  = HasScopeEnabled(request, ScopeType::Overview);
    const bool parade_enabled    = HasScopeEnabled(request, ScopeType::RgbParade);
    const bool vectorscope_enabled = HasScopeEnabled(request, ScopeType::Vectorscope);
    if (!frame || frame.image.backend != GpuBackend::Vulkan ||
        (!histogram_enabled && !waveform_enabled && !overview_enabled && !parade_enabled &&
         !vectorscope_enabled)) {
      return;
    }
    const auto* signal =
        static_cast<const VulkanStagedSignalResource*>(frame.ready_signal.resource.get());
    if (signal == nullptr || signal->slot_index < 0 || signal->slot_index >= kScopeSlotCount) {
      return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ScopeSlot&                  slot = slots_[static_cast<std::size_t>(signal->slot_index)];
    if (slot.ready.get() != signal || !backend_ || slot.staged.Empty()) {
      return;
    }
    if (slot.phase == ScopeSlot::Phase::Done) {
      // The newest staged frame again, with another request: a plot joined the mask of an
      // Inspect card. The editor renders no frame for that, so the staged frame is analyzed
      // again (#1599). A later staged frame makes this one stale. The analysis takes a new
      // generation, so the output is newer than the output of the earlier request.
      if (slot.generation + 1 != next_generation_) {
        return;
      }
      slot.generation = next_generation_++;
    } else if (slot.phase != ScopeSlot::Phase::Staged) {
      return;
    }
    const int width       = static_cast<int>(slot.staged.Width());
    const int height      = static_cast<int>(slot.staged.Height());
    const int sample_step = std::max(1, request.analysis_downsample);
    EnsureCounts(slot, request);

    const auto groups =
        WorkgroupsCovering(static_cast<std::uint32_t>((width + sample_step - 1) / sample_step),
                           static_cast<std::uint32_t>((height + sample_step - 1) / sample_step),
                           kernels::kGroupSize, kernels::kGroupSize);
    const std::array<VulkanImageBinding, 1> images{
        VulkanImageBinding{kernels::kInputBinding, &slot.staged}};
    if (histogram_enabled && !slot.histogram.Empty()) {
      backend_->FillBufferRange(slot.histogram, 0, slot.histogram.Bytes(), 0, *context_);
      const kernels::HistogramPushConstants push{
          slot.histogram.DeviceAddress(), static_cast<std::uint32_t>(width),
          static_cast<std::uint32_t>(height), static_cast<std::uint32_t>(sample_step),
          static_cast<std::uint32_t>(slot.histogram_bins)};
      RecordKernelDispatch(*backend_, *context_, kernels::HistogramDescriptor(), images,
                           PushConstantBytes(push), groups);
    }
    if (waveform_enabled && !slot.waveform.Empty()) {
      backend_->FillBufferRange(slot.waveform, 0, slot.waveform.Bytes(), 0, *context_);
      const kernels::WaveformPushConstants push{slot.waveform.DeviceAddress(),
                                                static_cast<std::uint32_t>(width),
                                                static_cast<std::uint32_t>(height),
                                                static_cast<std::uint32_t>(sample_step),
                                                static_cast<std::uint32_t>(slot.waveform_width),
                                                static_cast<std::uint32_t>(slot.waveform_width),
                                                static_cast<std::uint32_t>(slot.waveform_height)};
      RecordKernelDispatch(*backend_, *context_, kernels::WaveformDescriptor(), images,
                           PushConstantBytes(push), groups);
    }
    if (parade_enabled && !slot.parade.Empty()) {
      backend_->FillBufferRange(slot.parade, 0, slot.parade.Bytes(), 0, *context_);
      const kernels::ParadePushConstants push{slot.parade.DeviceAddress(),
                                              static_cast<std::uint32_t>(width),
                                              static_cast<std::uint32_t>(height),
                                              static_cast<std::uint32_t>(sample_step),
                                              static_cast<std::uint32_t>(slot.parade_width / 3),
                                              static_cast<std::uint32_t>(slot.parade_height)};
      RecordKernelDispatch(*backend_, *context_, kernels::ParadeDescriptor(), images,
                           PushConstantBytes(push), groups);
    }
    if (vectorscope_enabled && !slot.vectorscope.Empty()) {
      backend_->FillBufferRange(slot.vectorscope, 0, slot.vectorscope.Bytes(), 0, *context_);
      slot.vectorscope_luma = ComputeScopeVectorscopeLuma(frame.display_config.encoding_space);
      const kernels::VectorscopePushConstants push{
          slot.vectorscope.DeviceAddress(),
          static_cast<std::uint32_t>(width),
          static_cast<std::uint32_t>(height),
          static_cast<std::uint32_t>(sample_step),
          static_cast<std::uint32_t>(slot.vectorscope_size),
          slot.vectorscope_luma.red,
          slot.vectorscope_luma.blue};
      RecordKernelDispatch(*backend_, *context_, kernels::VectorscopeDescriptor(), images,
                           PushConstantBytes(push), groups);
    }
    if (overview_enabled && !slot.overview.Empty()) {
      const kernels::OverviewPushConstants push{
          slot.overview.DeviceAddress(), static_cast<std::uint32_t>(width),
          static_cast<std::uint32_t>(height), static_cast<std::uint32_t>(slot.overview_width),
          static_cast<std::uint32_t>(slot.overview_height)};
      RecordKernelDispatch(*backend_, *context_, kernels::OverviewDescriptor(), images,
                           PushConstantBytes(push),
                           WorkgroupsCovering(static_cast<std::uint32_t>(slot.overview_width),
                                              static_cast<std::uint32_t>(slot.overview_height),
                                              kernels::kGroupSize, kernels::kGroupSize));
    }
    RecordReadback(slot);
    backend_->SynchronizeRecordedWork(*context_);
    slot.phase = ScopeSlot::Phase::Done;
  }

  auto GetLatestOutput() -> ScopeOutputSet override {
    std::lock_guard<std::mutex> lock(mutex_);
    ScopeSlot*                  latest = nullptr;
    for (auto& slot : slots_) {
      if (slot.phase == ScopeSlot::Phase::Done &&
          (latest == nullptr || slot.generation > latest->generation)) {
        latest = &slot;
      }
    }
    if (latest == nullptr) {
      return {};
    }
    consumed_generation_ = std::max(consumed_generation_, latest->generation);
    ScopeOutputSet output;
    output.generation         = latest->generation;
    output.histogram_bins     = latest->histogram_bins;
    output.waveform_width     = latest->waveform_width;
    output.waveform_height    = latest->waveform_height;
    output.image_identity     = latest->image_identity;
    output.session_epoch      = latest->session_epoch;
    output.display_generation = latest->display_generation;
    if (latest->histogram_readback) {
      output.histogram_buffer = SharedGpuBufferHandle{
          GpuBackend::Vulkan,
          std::shared_ptr<void>(latest->histogram_readback, latest->histogram_readback.get()),
          latest->histogram_readback->size_bytes};
      output.histogram_valid = true;
    }
    if (latest->waveform_readback) {
      output.waveform_image.backend = GpuBackend::Vulkan;
      output.waveform_image.resource =
          std::shared_ptr<void>(latest->waveform_readback, latest->waveform_readback.get());
      output.waveform_image.width         = latest->waveform_width;
      output.waveform_image.height        = latest->waveform_height;
      output.waveform_image.row_bytes     = latest->waveform_readback->row_bytes;
      output.waveform_image.format        = FramePixelFormat::RGBA32F;
      output.waveform_image.resource_type = FrameWriteTargetType::LinearBuffer;
      output.waveform_valid               = true;
    }
    if (latest->parade_readback) {
      output.parade_image.backend = GpuBackend::Vulkan;
      output.parade_image.resource =
          std::shared_ptr<void>(latest->parade_readback, latest->parade_readback.get());
      output.parade_image.width         = latest->parade_width;
      output.parade_image.height        = latest->parade_height;
      output.parade_image.row_bytes     = latest->parade_readback->row_bytes;
      output.parade_image.format        = FramePixelFormat::RGBA32F;
      output.parade_image.resource_type = FrameWriteTargetType::LinearBuffer;
      output.parade_width               = latest->parade_width;
      output.parade_height              = latest->parade_height;
      output.parade_valid               = true;
    }
    if (latest->vectorscope_readback) {
      output.vectorscope_image.backend = GpuBackend::Vulkan;
      output.vectorscope_image.resource =
          std::shared_ptr<void>(latest->vectorscope_readback, latest->vectorscope_readback.get());
      output.vectorscope_image.width         = latest->vectorscope_size;
      output.vectorscope_image.height        = latest->vectorscope_size;
      output.vectorscope_image.row_bytes     = latest->vectorscope_readback->row_bytes;
      output.vectorscope_image.resource_type = FrameWriteTargetType::LinearBuffer;
      output.vectorscope_size                = latest->vectorscope_size;
      output.vectorscope_luma_red            = latest->vectorscope_luma.red;
      output.vectorscope_luma_blue           = latest->vectorscope_luma.blue;
      output.vectorscope_valid               = true;
    }
    if (latest->overview_readback) {
      output.overview_image.backend = GpuBackend::Vulkan;
      output.overview_image.resource =
          std::shared_ptr<void>(latest->overview_readback, latest->overview_readback.get());
      output.overview_image.width         = latest->overview_width;
      output.overview_image.height        = latest->overview_height;
      output.overview_image.row_bytes     = latest->overview_readback->row_bytes;
      output.overview_image.resource_type = FrameWriteTargetType::LinearBuffer;
      output.overview_width               = latest->overview_width;
      output.overview_height              = latest->overview_height;
      output.overview_valid               = true;
    }
    return output;
  }

  void ResizeResources(const ScopeRequest&) override {
    std::lock_guard<std::mutex> lock(mutex_);
    ResetSlots();
  }

  void ReleaseResources() override {
    std::lock_guard<std::mutex> lock(mutex_);
    ResetSlots();
    probe_values_.Reset();
    probe_readback_.reset();
    // A copy that the GUI thread still holds keeps its own memory.
    probe_image_memory_ = {};
    context_.reset();
    backend_.reset();
  }

  [[nodiscard]] auto SupportsProbeSampling() const -> bool override { return true; }

  auto SampleProbes(const FinalDisplayFrameView& frame, const std::vector<ScopeProbePixel>& pixels)
      -> std::vector<ScopeProbeValue> override {
    if (!frame || frame.image.backend != GpuBackend::Vulkan || pixels.empty() ||
        pixels.size() > kernels::kProbeMaxPoints) {
      return {};
    }
    const auto* signal =
        static_cast<const VulkanStagedSignalResource*>(frame.ready_signal.resource.get());
    if (signal == nullptr || signal->slot_index < 0 || signal->slot_index >= kScopeSlotCount) {
      return {};
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ScopeSlot&                  slot = slots_[static_cast<std::size_t>(signal->slot_index)];
    // A later frame took the slot: its staged image holds other pixels now.
    if (slot.phase == ScopeSlot::Phase::Idle || slot.ready.get() != signal || !backend_ ||
        slot.staged.Empty()) {
      return {};
    }
    constexpr std::size_t kValueBytes = sizeof(float) * 4U * kernels::kProbeMaxPoints;
    if (probe_values_.Empty()) {
      probe_values_ = backend_->CreateBuffer(kValueBytes);
    }
    if (!probe_readback_) {
      probe_readback_ = CreateReadback(kValueBytes, 0);
    }
    kernels::ProbePushConstants push{};
    push.values = probe_values_.DeviceAddress();
    push.width  = slot.staged.Width();
    push.height = slot.staged.Height();
    push.count  = static_cast<std::uint32_t>(pixels.size());
    for (std::size_t i = 0; i < pixels.size(); ++i) {
      push.points[2 * i]     = static_cast<std::uint32_t>(std::max(0, pixels[i].x));
      push.points[2 * i + 1] = static_cast<std::uint32_t>(std::max(0, pixels[i].y));
    }
    const std::array<VulkanImageBinding, 1> images{
        VulkanImageBinding{kernels::kInputBinding, &slot.staged}};
    RecordKernelDispatch(*backend_, *context_, kernels::ProbeDescriptor(), images,
                         PushConstantBytes(push),
                         WorkgroupsCovering(push.count, 1, kernels::kProbeGroupSize, 1));
    const auto&           functions = vulkan::VulkanContext::Instance().PipelineDeviceFunctions();
    const VkCommandBuffer command_buffer = backend_->BeginCommand(*context_);
    const VkBufferCopy    copy{0, 0, kValueBytes};
    functions.vkCmdCopyBuffer(command_buffer, probe_values_.Native(), probe_readback_->buffer, 1,
                              &copy);
    VkMemoryBarrier2 barrier{};
    barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers    = &barrier;
    functions.vkCmdPipelineBarrier2(command_buffer, &dependency);
    context_->NoteWrite();
    backend_->SynchronizeRecordedWork(*context_);

    std::array<float, 4U * kernels::kProbeMaxPoints> raw{};
    if (!probe_readback_->Read(std::as_writable_bytes(std::span(raw)))) {
      return {};
    }
    std::vector<ScopeProbeValue> values(pixels.size());
    for (std::size_t i = 0; i < pixels.size(); ++i) {
      values[i] = ScopeProbeValue{raw[4 * i], raw[4 * i + 1], raw[4 * i + 2]};
    }
    return values;
  }

  auto ReadProbeImage(const FinalDisplayFrameView& frame)
      -> std::shared_ptr<const ScopeProbeImage> override {
    if (!frame || frame.image.backend != GpuBackend::Vulkan) {
      return nullptr;
    }
    const auto* signal =
        static_cast<const VulkanStagedSignalResource*>(frame.ready_signal.resource.get());
    if (signal == nullptr || signal->slot_index < 0 || signal->slot_index >= kScopeSlotCount) {
      return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ScopeSlot&                  slot = slots_[static_cast<std::size_t>(signal->slot_index)];
    if (slot.phase == ScopeSlot::Phase::Idle || slot.ready.get() != signal || !backend_ ||
        slot.staged.Empty()) {
      return nullptr;
    }
    const std::uint32_t width  = slot.staged.Width();
    const std::uint32_t height = slot.staged.Height();
    const std::size_t   bytes =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * kProbeImageTexelBytes;
    auto                                    memory = AcquireProbeImageMemory(bytes);

    const kernels::ProbeImagePushConstants  push{memory.address, width, height};
    const std::array<VulkanImageBinding, 1> images{
        VulkanImageBinding{kernels::kInputBinding, &slot.staged}};
    RecordKernelDispatch(
        *backend_, *context_, kernels::ProbeImageDescriptor(), images, PushConstantBytes(push),
        WorkgroupsCovering(width, height, kernels::kGroupSize, kernels::kGroupSize));
    const auto&           functions = vulkan::VulkanContext::Instance().PipelineDeviceFunctions();
    const VkCommandBuffer command_buffer = backend_->BeginCommand(*context_);
    VkMemoryBarrier2      barrier{};
    barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers    = &barrier;
    functions.vkCmdPipelineBarrier2(command_buffer, &dependency);
    context_->NoteWrite();
    backend_->SynchronizeRecordedWork(*context_);
    if (vmaInvalidateAllocation(memory.resource->allocator, memory.resource->allocation, 0,
                                bytes) != VK_SUCCESS) {
      return nullptr;
    }

    auto image    = std::make_shared<ScopeProbeImage>();
    image->width  = static_cast<int>(width);
    image->height = static_cast<int>(height);
    image->codes  = static_cast<const std::uint16_t*>(memory.resource->mapped);
    image->owner  = memory.resource;
    return image;
  }

  void ReleaseProbeImages() override {
    std::lock_guard<std::mutex> lock(mutex_);
    probe_image_memory_ = {};
  }

 private:
  /// Bytes of one pixel of a probe host copy: four 16-bit codes.
  static constexpr std::size_t kProbeImageTexelBytes = 4U * sizeof(std::uint16_t);

  struct ProbeImageMemory {
    std::shared_ptr<VulkanReadbackResource> resource;
    VkDeviceAddress                         address = 0;
  };

  /// Host-visible memory of at least @p bytes that the probe host copy kernel writes. A memory
  /// that no ScopeProbeImage holds any more is used again; the GUI thread may still read the
  /// copy of the previous frame while the next one is written to the other memory.
  auto AcquireProbeImageMemory(std::size_t bytes) -> ProbeImageMemory {
    for (auto& memory : probe_image_memory_) {
      if (memory.resource && memory.resource.use_count() == 1 &&
          memory.resource->size_bytes >= bytes) {
        return memory;
      }
    }
    // Replace a free memory that is too small, else one that a copy still holds (the holder
    // keeps its memory alive until it lets the copy go).
    auto* target = &probe_image_memory_[0];
    for (auto& memory : probe_image_memory_) {
      if (!memory.resource || memory.resource.use_count() == 1) {
        target = &memory;
        break;
      }
    }
    auto resource       = std::make_shared<VulkanReadbackResource>();
    resource->allocator = vulkan::VulkanContext::Instance().PipelineAllocator();
    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size  = bytes;
    buffer_info.usage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VmaAllocationCreateInfo allocation_info{};
    allocation_info.usage = VMA_MEMORY_USAGE_AUTO;
    allocation_info.flags =
        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    vulkan::ThrowIfVulkanError(vmaCreateBuffer(resource->allocator, &buffer_info, &allocation_info,
                                               &resource->buffer, &resource->allocation, &info),
                               "vmaCreateBuffer(scope probe image)");
    resource->mapped     = info.pMappedData;
    resource->size_bytes = bytes;
    VkBufferDeviceAddressInfo address_info{};
    address_info.sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    address_info.buffer = resource->buffer;
    const auto& context = vulkan::VulkanContext::Instance();
    target->address     = context.PipelineDeviceFunctions().vkGetBufferDeviceAddress(
        context.PipelineQueue().device, &address_info);
    target->resource = std::move(resource);
    return *target;
  }

  /// The backend and the command context of the analyzer; false without a Vulkan context.
  auto EnsureDevice() -> bool {
    if (backend_) {
      return true;
    }
    if (!vulkan::VulkanContext::IsCreated()) {
      return false;
    }
    backend_ = std::make_unique<VulkanBackend>();
    context_ = std::make_unique<VulkanCommandContext>();
    context_->SetQueueTraceSource("scope");
    return true;
  }

  void ResetSlots() {
    if (backend_ && context_) {
      try {
        backend_->Wait(*context_);
      } catch (...) {
      }
    }
    for (auto& slot : slots_) {
      slot.Reset();
    }
  }

  void ReclaimConsumedSlots() {
    for (auto& slot : slots_) {
      if (slot.phase == ScopeSlot::Phase::Done && slot.generation < consumed_generation_) {
        slot.phase = ScopeSlot::Phase::Idle;
      }
    }
  }

  auto AcquireIdleSlot() -> ScopeSlot* {
    ScopeSlot* oldest = nullptr;
    for (auto& slot : slots_) {
      if (slot.phase == ScopeSlot::Phase::Idle) {
        return &slot;
      }
      if (slot.phase == ScopeSlot::Phase::Staged &&
          (oldest == nullptr || slot.generation < oldest->generation)) {
        oldest = &slot;
      }
    }
    if (oldest != nullptr) {
      oldest->phase = ScopeSlot::Phase::Idle;
    }
    return oldest;
  }

  void EnsureStagedImage(ScopeSlot& slot, int width, int height) {
    if (slot.staged.Empty() || slot.staged.Width() != static_cast<std::uint32_t>(width) ||
        slot.staged.Height() != static_cast<std::uint32_t>(height)) {
      slot.staged =
          backend_->CreateTexture2D(static_cast<std::uint32_t>(width),
                                    static_cast<std::uint32_t>(height), TextureFormat::Rgba32f);
    }
    if (!slot.staged_resource || slot.staged_resource->image != slot.staged.Native()) {
      slot.staged_resource         = std::make_shared<VulkanImageResource>();
      slot.staged_resource->image  = slot.staged.Native();
      slot.staged_resource->width  = width;
      slot.staged_resource->height = height;
    }
  }

  void EnsureCounts(ScopeSlot& slot, const ScopeRequest& request) {
    if (HasScopeEnabled(request, ScopeType::Histogram)) {
      const int         bins  = ClampPositive(request.histogram_bins, 256);
      const std::size_t bytes = static_cast<std::size_t>(bins) * 3U * sizeof(std::uint32_t);
      if (slot.histogram.Empty() || slot.histogram.Bytes() != bytes) {
        slot.histogram = backend_->CreateBuffer(bytes);
      }
      // A readback that an earlier output still holds is not written again.
      if (!slot.histogram_readback || slot.histogram_readback->size_bytes != bytes ||
          slot.histogram_readback.use_count() > 1) {
        slot.histogram_readback = CreateReadback(bytes, 0);
      }
      slot.histogram_bins = bins;
    } else {
      slot.histogram.Reset();
      slot.histogram_readback.reset();
      slot.histogram_bins = 0;
    }
    if (HasScopeEnabled(request, ScopeType::Waveform)) {
      const int         columns = ClampPositive(request.waveform_width, 384);
      const int         rows    = ClampPositive(request.waveform_height, 192);
      const std::size_t row     = static_cast<std::size_t>(columns) * kCellBytes;
      const std::size_t bytes   = row * static_cast<std::size_t>(rows);
      if (slot.waveform.Empty() || slot.waveform.Bytes() != bytes) {
        slot.waveform = backend_->CreateBuffer(bytes);
      }
      if (!slot.waveform_readback || slot.waveform_readback->size_bytes != bytes ||
          slot.waveform_readback.use_count() > 1) {
        slot.waveform_readback = CreateReadback(bytes, row);
      }
      slot.waveform_width  = columns;
      slot.waveform_height = rows;
    } else {
      slot.waveform.Reset();
      slot.waveform_readback.reset();
      slot.waveform_width  = 0;
      slot.waveform_height = 0;
    }
    if (HasScopeEnabled(request, ScopeType::RgbParade)) {
      const int         columns = 3 * ScopeParadeChannelColumns(request.parade_width);
      const int         rows    = ClampPositive(request.parade_height, 192);
      const std::size_t row     = static_cast<std::size_t>(columns) * kCellBytes;
      const std::size_t bytes   = row * static_cast<std::size_t>(rows);
      if (slot.parade.Empty() || slot.parade.Bytes() != bytes) {
        slot.parade = backend_->CreateBuffer(bytes);
      }
      if (!slot.parade_readback || slot.parade_readback->size_bytes != bytes ||
          slot.parade_readback.use_count() > 1) {
        slot.parade_readback = CreateReadback(bytes, row);
      }
      slot.parade_width  = columns;
      slot.parade_height = rows;
    } else {
      slot.parade.Reset();
      slot.parade_readback.reset();
      slot.parade_width  = 0;
      slot.parade_height = 0;
    }
    if (HasScopeEnabled(request, ScopeType::Vectorscope)) {
      const int         size  = ClampPositive(request.vectorscope_size, 256);
      const std::size_t row   = static_cast<std::size_t>(size) * sizeof(std::uint32_t);
      const std::size_t bytes = row * static_cast<std::size_t>(size);
      if (slot.vectorscope.Empty() || slot.vectorscope.Bytes() != bytes) {
        slot.vectorscope = backend_->CreateBuffer(bytes);
      }
      if (!slot.vectorscope_readback || slot.vectorscope_readback->size_bytes != bytes ||
          slot.vectorscope_readback.use_count() > 1) {
        slot.vectorscope_readback = CreateReadback(bytes, row);
      }
      slot.vectorscope_size = size;
    } else {
      slot.vectorscope.Reset();
      slot.vectorscope_readback.reset();
      slot.vectorscope_size = 0;
    }
    const auto overview = HasScopeEnabled(request, ScopeType::Overview)
                              ? ComputeScopeOverviewSize(static_cast<int>(slot.staged.Width()),
                                                         static_cast<int>(slot.staged.Height()),
                                                         request.overview_long_edge)
                              : ScopeOverviewSize{};
    if (overview.width > 0 && overview.height > 0) {
      const std::size_t row   = static_cast<std::size_t>(overview.width) * 4U;
      const std::size_t bytes = row * static_cast<std::size_t>(overview.height);
      if (slot.overview.Empty() || slot.overview.Bytes() != bytes) {
        slot.overview = backend_->CreateBuffer(bytes);
      }
      if (!slot.overview_readback || slot.overview_readback->size_bytes != bytes ||
          slot.overview_readback.use_count() > 1) {
        slot.overview_readback = CreateReadback(bytes, row);
      }
      slot.overview_width  = overview.width;
      slot.overview_height = overview.height;
    } else {
      slot.overview.Reset();
      slot.overview_readback.reset();
      slot.overview_width  = 0;
      slot.overview_height = 0;
    }
  }

  /// Records the copy of the frame image into the staged image of @p slot and waits for it.
  void CopyIntoSlot(ScopeSlot& slot, const VulkanImageResource& source, int width, int height) {
    const auto&           functions = vulkan::VulkanContext::Instance().PipelineDeviceFunctions();
    const VkCommandBuffer command_buffer = backend_->BeginCommand(*context_);
    backend_->PrepareImage(slot.staged, *context_);
    VkImageCopy region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 1};
    functions.vkCmdCopyImage(command_buffer, source.image, VK_IMAGE_LAYOUT_GENERAL,
                             slot.staged.Native(), VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    context_->NoteWrite();
    backend_->SynchronizeRecordedWork(*context_);
  }

  /// Records the copies of the counts and the Overview to the host-visible memory, then a barrier
  /// for host reads. EnsureCounts keeps a buffer and its readback only for the plots of the
  /// request, so every pair present is copied.
  void RecordReadback(ScopeSlot& slot) {
    const auto&           functions = vulkan::VulkanContext::Instance().PipelineDeviceFunctions();
    const VkCommandBuffer command_buffer = backend_->BeginCommand(*context_);
    const auto            copy_out = [&](const VulkanBackend::Buffer&                   source,
                              const std::shared_ptr<VulkanReadbackResource>& readback) {
      if (source.Empty() || !readback) {
        return;
      }
      const VkBufferCopy copy{0, 0, source.Bytes()};
      functions.vkCmdCopyBuffer(command_buffer, source.Native(), readback->buffer, 1, &copy);
    };
    copy_out(slot.histogram, slot.histogram_readback);
    copy_out(slot.waveform, slot.waveform_readback);
    copy_out(slot.overview, slot.overview_readback);
    copy_out(slot.parade, slot.parade_readback);
    copy_out(slot.vectorscope, slot.vectorscope_readback);
    VkMemoryBarrier2 barrier{};
    barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask  = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers    = &barrier;
    functions.vkCmdPipelineBarrier2(command_buffer, &dependency);
    context_->NoteWrite();
  }

  std::unique_ptr<VulkanBackend>         backend_;
  std::unique_ptr<VulkanCommandContext>  context_;
  std::array<ScopeSlot, kScopeSlotCount> slots_{};
  // The color probe (#1388): the float4 values of SampleProbes and their host-visible copy.
  VulkanBackend::Buffer                   probe_values_;
  std::shared_ptr<VulkanReadbackResource> probe_readback_;
  // The memories of the probe host copies (ReadProbeImage): two, so the copy of the next frame
  // never writes the memory of the copy that the GUI thread reads.
  std::array<ProbeImageMemory, 2>         probe_image_memory_{};
  std::chrono::steady_clock::time_point  last_stage_time_{};
  uint64_t                               next_generation_     = 1;
  uint64_t                               consumed_generation_ = 0;
  std::mutex                             mutex_;
};

}  // namespace

auto CreateVulkanScopeAnalyzer() -> std::shared_ptr<IScopeAnalyzer> {
  return std::make_shared<VulkanScopeAnalyzerImpl>();
}

}  // namespace alcedo

#endif  // HAVE_VULKAN
